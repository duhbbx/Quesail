package db

import (
	"context"
	"fmt"
	"time"
)

const migrationV12ID = "0012_ai_mcp_v12"

func aiMCPTables() []TableSpec {
	return []TableSpec{
		{
			Name: "mcp_token",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "user_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "username", Type: "VARCHAR(64)", NotNull: true},
				{Name: "token_prefix", Type: "VARCHAR(24)", NotNull: true},
				{Name: "token_hash", Type: "VARCHAR(64)", NotNull: true},
				{Name: "max_permission", Type: "VARCHAR(24)", NotNull: true},
				{Name: "allowed_asset_ids_json", Type: "CLOB_TEXT", NotNull: true},
				{Name: "expire_ms", Type: "BIGINT", NotNull: true},
				{Name: "last_used_ms", Type: "BIGINT", NotNull: true},
				{Name: "revoked", Type: "SMALLINT", NotNull: true},
				{Name: "created_by", Type: "VARCHAR(64)", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "mcp_audit_log",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "transport", Type: "VARCHAR(24)", NotNull: true},
				{Name: "client_name", Type: "VARCHAR(128)"},
				{Name: "user_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "username", Type: "VARCHAR(64)", NotNull: true},
				{Name: "token_id", Type: "VARCHAR(36)"},
				{Name: "tool_name", Type: "VARCHAR(64)", NotNull: true},
				{Name: "asset_id", Type: "VARCHAR(36)"},
				{Name: "asset_name", Type: "VARCHAR(128)"},
				{Name: "database_name", Type: "VARCHAR(128)"},
				{Name: "status", Type: "VARCHAR(24)", NotNull: true},
				{Name: "summary", Type: "VARCHAR(512)"},
				{Name: "elapsed_ms", Type: "BIGINT", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
			},
		},
	}
}

func aiMCPIndexes() []IndexSpec {
	return []IndexSpec{
		{Name: "idx_mcp_token_hash", Table: "mcp_token", Columns: []string{"token_hash"}},
		{Name: "idx_mcp_token_user", Table: "mcp_token", Columns: []string{"user_id"}},
		{Name: "idx_mcp_audit_created", Table: "mcp_audit_log", Columns: []string{"created_ms"}},
	}
}

func (s *Store) migrateAIMCP(ctx context.Context) error {
	for _, tbl := range aiMCPTables() {
		if err := s.ensureTable(ctx, tbl); err != nil {
			return fmt.Errorf("ensure table %s: %w", tbl.Name, err)
		}
	}
	for _, idx := range aiMCPIndexes() {
		if err := s.ensureIndex(ctx, idx); err != nil {
			return fmt.Errorf("ensure index %s: %w", idx.Name, err)
		}
	}
	var count int
	if err := s.queryRow(ctx, "SELECT COUNT(*) FROM schema_migrations WHERE version_id = ?", migrationV12ID).Scan(&count); err == nil && count == 0 {
		_, _ = s.execWrite(ctx, "INSERT INTO schema_migrations (version_id, applied_ms) VALUES (?, ?)", migrationV12ID, time.Now().UnixMilli())
	}
	return nil
}
