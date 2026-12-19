package db

import (
	"context"
	"fmt"
	"time"
)

const migrationV14ID = "0014_ai_mcp_p2_v14"

func aiMCPP2Tables() []TableSpec {
	return []TableSpec{
		{
			Name: "ai_glossary_entry",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "term", Type: "VARCHAR(128)", NotNull: true},
				{Name: "aliases", Type: "VARCHAR(255)"},
				{Name: "category", Type: "VARCHAR(32)", NotNull: true},
				{Name: "definition", Type: "CLOB_TEXT", NotNull: true},
				{Name: "sql_snippet", Type: "CLOB_TEXT"},
				{Name: "asset_id", Type: "VARCHAR(36)"},
				{Name: "tags", Type: "VARCHAR(255)"},
				{Name: "enabled", Type: "SMALLINT", NotNull: true},
				{Name: "created_by", Type: "VARCHAR(64)", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "mcp_token_guard",
			Columns: []ColumnSpec{
				{Name: "token_id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "allowed_cidrs_json", Type: "CLOB_TEXT", NotNull: true},
				{Name: "rate_limit_rpm", Type: "INTEGER", NotNull: true},
			},
		},
	}
}

func aiMCPP2Indexes() []IndexSpec {
	return []IndexSpec{
		{Name: "idx_ai_glossary_asset", Table: "ai_glossary_entry", Columns: []string{"asset_id", "updated_ms"}},
	}
}

func (s *Store) migrateAIMCPP2(ctx context.Context) error {
	for _, tbl := range aiMCPP2Tables() {
		if err := s.ensureTable(ctx, tbl); err != nil {
			return fmt.Errorf("ensure table %s: %w", tbl.Name, err)
		}
	}
	for _, idx := range aiMCPP2Indexes() {
		if err := s.ensureIndex(ctx, idx); err != nil {
			return fmt.Errorf("ensure index %s: %w", idx.Name, err)
		}
	}
	var count int
	if err := s.queryRow(ctx, "SELECT COUNT(*) FROM schema_migrations WHERE version_id = ?", migrationV14ID).Scan(&count); err == nil && count == 0 {
		_, _ = s.execWrite(ctx, "INSERT INTO schema_migrations (version_id, applied_ms) VALUES (?, ?)", migrationV14ID, time.Now().UnixMilli())
	}
	return nil
}
