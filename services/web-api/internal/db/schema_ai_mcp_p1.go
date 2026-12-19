package db

import (
	"context"
	"fmt"
	"time"
)

const migrationV13ID = "0013_ai_mcp_p1_v13"

func aiMCPP1Tables() []TableSpec {
	return []TableSpec{
		{
			Name: "ai_chat_session",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "user_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "username", Type: "VARCHAR(64)", NotNull: true},
				{Name: "title", Type: "VARCHAR(160)", NotNull: true},
				{Name: "asset_id", Type: "VARCHAR(36)"},
				{Name: "asset_name", Type: "VARCHAR(128)"},
				{Name: "database_name", Type: "VARCHAR(128)"},
				{Name: "schema_name", Type: "VARCHAR(128)"},
				{Name: "model_id", Type: "VARCHAR(64)"},
				{Name: "messages_json", Type: "CLOB_TEXT", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "ai_chat_audit",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "user_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "username", Type: "VARCHAR(64)", NotNull: true},
				{Name: "model_id", Type: "VARCHAR(64)"},
				{Name: "model_name", Type: "VARCHAR(128)"},
				{Name: "asset_id", Type: "VARCHAR(36)"},
				{Name: "asset_name", Type: "VARCHAR(128)"},
				{Name: "mode", Type: "VARCHAR(32)", NotNull: true},
				{Name: "status", Type: "VARCHAR(24)", NotNull: true},
				{Name: "fallback_from", Type: "VARCHAR(128)"},
				{Name: "redacted_count", Type: "INTEGER", NotNull: true},
				{Name: "est_prompt_tokens", Type: "INTEGER", NotNull: true},
				{Name: "est_output_tokens", Type: "INTEGER", NotNull: true},
				{Name: "elapsed_ms", Type: "BIGINT", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
			},
		},
	}
}

func aiMCPP1Indexes() []IndexSpec {
	return []IndexSpec{
		{Name: "idx_ai_session_user_upd", Table: "ai_chat_session", Columns: []string{"user_id", "updated_ms"}},
		{Name: "idx_ai_audit_created", Table: "ai_chat_audit", Columns: []string{"created_ms"}},
		{Name: "idx_ai_audit_user_created", Table: "ai_chat_audit", Columns: []string{"user_id", "created_ms"}},
	}
}

func (s *Store) migrateAIMCPP1(ctx context.Context) error {
	for _, tbl := range aiMCPP1Tables() {
		if err := s.ensureTable(ctx, tbl); err != nil {
			return fmt.Errorf("ensure table %s: %w", tbl.Name, err)
		}
	}
	for _, idx := range aiMCPP1Indexes() {
		if err := s.ensureIndex(ctx, idx); err != nil {
			return fmt.Errorf("ensure index %s: %w", idx.Name, err)
		}
	}
	var count int
	if err := s.queryRow(ctx, "SELECT COUNT(*) FROM schema_migrations WHERE version_id = ?", migrationV13ID).Scan(&count); err == nil && count == 0 {
		_, _ = s.execWrite(ctx, "INSERT INTO schema_migrations (version_id, applied_ms) VALUES (?, ?)", migrationV13ID, time.Now().UnixMilli())
	}
	return nil
}
