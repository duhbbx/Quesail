package db

import (
	"context"
	"database/sql"
	"encoding/json"
	"errors"
	"time"
)

func scanMCPToken(row interface{ Scan(...any) error }) (MCPToken, error) {
	var t MCPToken
	var allowedRaw sql.NullString
	var revokedInt int
	if err := row.Scan(
		&t.ID, &t.Name, &t.UserID, &t.Username, &t.TokenPrefix, &t.TokenHash,
		&t.MaxPermission, &allowedRaw, &t.ExpireMs, &t.LastUsedMs,
		&revokedInt, &t.CreatedBy, &t.CreatedMs,
	); err != nil {
		return MCPToken{}, err
	}
	t.Revoked = revokedInt != 0
	t.AllowedAssetIDs = make([]string, 0)
	if allowedRaw.String != "" {
		_ = json.Unmarshal([]byte(allowedRaw.String), &t.AllowedAssetIDs)
	}
	return t, nil
}

func (s *Store) CreateMCPToken(ctx context.Context, t MCPToken) (MCPToken, error) {
	if t.ID == "" {
		t.ID = NewUUIDv7()
	}
	if t.CreatedMs == 0 {
		t.CreatedMs = time.Now().UnixMilli()
	}
	if t.AllowedAssetIDs == nil {
		t.AllowedAssetIDs = []string{}
	}
	rawAllowed, _ := json.Marshal(t.AllowedAssetIDs)
	_, err := s.execWrite(ctx,
		`INSERT INTO mcp_token (id, name, user_id, username, token_prefix, token_hash, max_permission, allowed_asset_ids_json, expire_ms, last_used_ms, revoked, created_by, created_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		t.ID, t.Name, t.UserID, t.Username, t.TokenPrefix, t.TokenHash,
		t.MaxPermission, string(rawAllowed), t.ExpireMs, t.LastUsedMs,
		boolToSmallInt(t.Revoked), t.CreatedBy, t.CreatedMs,
	)
	return t, err
}

func (s *Store) ListMCPTokens(ctx context.Context) ([]MCPToken, error) {
	rows, err := s.queryRows(ctx,
		`SELECT id, name, user_id, username, token_prefix, token_hash, max_permission, allowed_asset_ids_json, expire_ms, last_used_ms, revoked, created_by, created_ms
		 FROM mcp_token ORDER BY created_ms DESC`)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]MCPToken, 0)
	for rows.Next() {
		tok, err := scanMCPToken(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, tok)
	}
	return out, rows.Err()
}

func (s *Store) GetMCPTokenByHash(ctx context.Context, hash string) (MCPToken, error) {
	tok, err := scanMCPToken(s.queryRow(ctx,
		`SELECT id, name, user_id, username, token_prefix, token_hash, max_permission, allowed_asset_ids_json, expire_ms, last_used_ms, revoked, created_by, created_ms
		 FROM mcp_token WHERE token_hash = ?`, hash))
	if errors.Is(err, sql.ErrNoRows) {
		return MCPToken{}, ErrNotFound
	}
	return tok, err
}

func (s *Store) TouchMCPTokenLastUsed(ctx context.Context, id string, tsMs int64) error {
	_, err := s.execWrite(ctx, "UPDATE mcp_token SET last_used_ms = ? WHERE id = ?", tsMs, id)
	return err
}

func (s *Store) RevokeMCPToken(ctx context.Context, id string) error {
	_, err := s.execWrite(ctx, "UPDATE mcp_token SET revoked = 1 WHERE id = ?", id)
	return err
}

func (s *Store) DeleteMCPToken(ctx context.Context, id string) error {
	_, err := s.execWrite(ctx, "DELETE FROM mcp_token WHERE id = ?", id)
	return err
}

func (s *Store) CreateMCPAuditRecord(ctx context.Context, rec MCPAuditRecord) (MCPAuditRecord, error) {
	if rec.ID == "" {
		rec.ID = NewUUIDv7()
	}
	if rec.CreatedMs == 0 {
		rec.CreatedMs = time.Now().UnixMilli()
	}
	if len(rec.Summary) > 500 {
		rec.Summary = rec.Summary[:500]
	}
	_, err := s.execWrite(ctx,
		`INSERT INTO mcp_audit_log (id, transport, client_name, user_id, username, token_id, tool_name, asset_id, asset_name, database_name, status, summary, elapsed_ms, created_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		rec.ID, rec.Transport, rec.ClientName, rec.UserID, rec.Username, rec.TokenID,
		rec.ToolName, rec.AssetID, rec.AssetName, rec.DatabaseName, rec.Status,
		rec.Summary, rec.ElapsedMs, rec.CreatedMs,
	)
	return rec, err
}

func (s *Store) ListMCPAuditRecords(ctx context.Context, limit int) ([]MCPAuditRecord, error) {
	if limit <= 0 || limit > 500 {
		limit = 200
	}
	rows, err := s.queryRows(ctx,
		`SELECT id, transport, client_name, user_id, username, token_id, tool_name, asset_id, asset_name, database_name, status, summary, elapsed_ms, created_ms
		 FROM mcp_audit_log ORDER BY created_ms DESC LIMIT ?`, limit)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]MCPAuditRecord, 0)
	for rows.Next() {
		var r MCPAuditRecord
		var clientName, tokenID, assetID, assetName, dbName, summary sql.NullString
		if err := rows.Scan(
			&r.ID, &r.Transport, &clientName, &r.UserID, &r.Username, &tokenID,
			&r.ToolName, &assetID, &assetName, &dbName, &r.Status, &summary,
			&r.ElapsedMs, &r.CreatedMs,
		); err != nil {
			return nil, err
		}
		r.ClientName = clientName.String
		r.TokenID = tokenID.String
		r.AssetID = assetID.String
		r.AssetName = assetName.String
		r.DatabaseName = dbName.String
		r.Summary = summary.String
		out = append(out, r)
	}
	return out, rows.Err()
}

func (s *Store) ClearMCPAuditRecords(ctx context.Context) error {
	_, err := s.execWrite(ctx, "DELETE FROM mcp_audit_log")
	return err
}
