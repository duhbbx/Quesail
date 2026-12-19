package db

import (
	"context"
	"database/sql"
	"encoding/json"
	"errors"
	"strings"
	"time"
)

func scanAIGlossaryEntry(row interface{ Scan(...any) error }) (AIGlossaryEntry, error) {
	var e AIGlossaryEntry
	var aliases, sqlSnip, assetID, tags sql.NullString
	var enabledInt int
	if err := row.Scan(
		&e.ID, &e.Term, &aliases, &e.Category, &e.Definition, &sqlSnip,
		&assetID, &tags, &enabledInt, &e.CreatedBy, &e.UpdatedMs, &e.CreatedMs,
	); err != nil {
		return AIGlossaryEntry{}, err
	}
	e.Aliases = aliases.String
	e.SQLSnippet = sqlSnip.String
	e.AssetID = assetID.String
	e.Tags = tags.String
	e.Enabled = enabledInt != 0
	return e, nil
}

func (s *Store) ListAIGlossaryEntries(ctx context.Context, assetID, query string, enabledOnly bool) ([]AIGlossaryEntry, error) {
	conds := []string{"1=1"}
	args := make([]any, 0, 4)
	if enabledOnly {
		conds = append(conds, "enabled = 1")
	}
	if a := strings.TrimSpace(assetID); a != "" {
		conds = append(conds, "(asset_id = '' OR asset_id IS NULL OR asset_id = ?)")
		args = append(args, a)
	}
	if q := strings.TrimSpace(query); q != "" {
		like := "%" + strings.ToLower(q) + "%"
		conds = append(conds, "(LOWER(term) LIKE ? OR LOWER(aliases) LIKE ? OR LOWER(definition) LIKE ? OR LOWER(tags) LIKE ?)")
		args = append(args, like, like, like, like)
	}
	rows, err := s.queryRows(ctx,
		`SELECT id, term, aliases, category, definition, sql_snippet, asset_id, tags, enabled, created_by, updated_ms, created_ms
		 FROM ai_glossary_entry WHERE `+strings.Join(conds, " AND ")+` ORDER BY updated_ms DESC LIMIT 200`, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]AIGlossaryEntry, 0)
	for rows.Next() {
		item, err := scanAIGlossaryEntry(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, item)
	}
	return out, rows.Err()
}

func (s *Store) UpsertAIGlossaryEntry(ctx context.Context, e AIGlossaryEntry) (AIGlossaryEntry, error) {
	now := time.Now().UnixMilli()
	if e.ID == "" {
		e.ID = NewUUIDv7()
	}
	if e.Category == "" {
		e.Category = "term"
	}
	e.UpdatedMs = now
	var existingCreated int64
	err := s.queryRow(ctx, "SELECT created_ms FROM ai_glossary_entry WHERE id = ?", e.ID).Scan(&existingCreated)
	if errors.Is(err, sql.ErrNoRows) {
		e.CreatedMs = now
		_, err = s.execWrite(ctx,
			`INSERT INTO ai_glossary_entry (id, term, aliases, category, definition, sql_snippet, asset_id, tags, enabled, created_by, updated_ms, created_ms)
			 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
			e.ID, e.Term, e.Aliases, e.Category, e.Definition, e.SQLSnippet,
			e.AssetID, e.Tags, boolToSmallInt(e.Enabled), e.CreatedBy, e.UpdatedMs, e.CreatedMs,
		)
		return e, err
	}
	if err != nil {
		return AIGlossaryEntry{}, err
	}
	e.CreatedMs = existingCreated
	_, err = s.execWrite(ctx,
		`UPDATE ai_glossary_entry
		 SET term = ?, aliases = ?, category = ?, definition = ?, sql_snippet = ?, asset_id = ?, tags = ?, enabled = ?, updated_ms = ?
		 WHERE id = ?`,
		e.Term, e.Aliases, e.Category, e.Definition, e.SQLSnippet,
		e.AssetID, e.Tags, boolToSmallInt(e.Enabled), e.UpdatedMs, e.ID,
	)
	return e, err
}

func (s *Store) DeleteAIGlossaryEntry(ctx context.Context, id string) error {
	_, err := s.execWrite(ctx, "DELETE FROM ai_glossary_entry WHERE id = ?", id)
	return err
}

func (s *Store) UpsertMCPTokenGuard(ctx context.Context, g MCPTokenGuard) error {
	if g.AllowedCIDRs == nil {
		g.AllowedCIDRs = []string{}
	}
	raw, _ := json.Marshal(g.AllowedCIDRs)
	var existing string
	err := s.queryRow(ctx, "SELECT token_id FROM mcp_token_guard WHERE token_id = ?", g.TokenID).Scan(&existing)
	if errors.Is(err, sql.ErrNoRows) {
		_, err = s.execWrite(ctx,
			"INSERT INTO mcp_token_guard (token_id, allowed_cidrs_json, rate_limit_rpm) VALUES (?, ?, ?)",
			g.TokenID, string(raw), g.RateLimitRPM,
		)
		return err
	}
	if err != nil {
		return err
	}
	_, err = s.execWrite(ctx,
		"UPDATE mcp_token_guard SET allowed_cidrs_json = ?, rate_limit_rpm = ? WHERE token_id = ?",
		string(raw), g.RateLimitRPM, g.TokenID,
	)
	return err
}

func (s *Store) GetMCPTokenGuard(ctx context.Context, tokenID string) (MCPTokenGuard, error) {
	var g MCPTokenGuard
	var raw sql.NullString
	err := s.queryRow(ctx,
		"SELECT token_id, allowed_cidrs_json, rate_limit_rpm FROM mcp_token_guard WHERE token_id = ?", tokenID,
	).Scan(&g.TokenID, &raw, &g.RateLimitRPM)
	if errors.Is(err, sql.ErrNoRows) {
		return MCPTokenGuard{TokenID: tokenID, AllowedCIDRs: []string{}}, nil
	}
	if err != nil {
		return MCPTokenGuard{}, err
	}
	g.AllowedCIDRs = []string{}
	if raw.String != "" {
		_ = json.Unmarshal([]byte(raw.String), &g.AllowedCIDRs)
	}
	return g, nil
}

func (s *Store) ListMCPTokenGuards(ctx context.Context) (map[string]MCPTokenGuard, error) {
	rows, err := s.queryRows(ctx, "SELECT token_id, allowed_cidrs_json, rate_limit_rpm FROM mcp_token_guard")
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := map[string]MCPTokenGuard{}
	for rows.Next() {
		var g MCPTokenGuard
		var raw sql.NullString
		if err := rows.Scan(&g.TokenID, &raw, &g.RateLimitRPM); err != nil {
			return nil, err
		}
		g.AllowedCIDRs = []string{}
		if raw.String != "" {
			_ = json.Unmarshal([]byte(raw.String), &g.AllowedCIDRs)
		}
		out[g.TokenID] = g
	}
	return out, rows.Err()
}

func (s *Store) UpdateMCPTokenSecret(ctx context.Context, id, prefix, hash string) error {
	_, err := s.execWrite(ctx, "UPDATE mcp_token SET token_prefix = ?, token_hash = ? WHERE id = ?", prefix, hash, id)
	return err
}
