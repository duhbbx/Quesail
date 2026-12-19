package db

import (
	"context"
	"database/sql"
	"encoding/json"
	"errors"
	"strings"
	"time"
)

func scanAIChatSession(row interface{ Scan(...any) error }) (AIChatSession, error) {
	var s AIChatSession
	var assetID, assetName, dbName, schemaName, modelID, msgsRaw sql.NullString
	if err := row.Scan(
		&s.ID, &s.UserID, &s.Username, &s.Title, &assetID, &assetName,
		&dbName, &schemaName, &modelID, &msgsRaw, &s.UpdatedMs, &s.CreatedMs,
	); err != nil {
		return AIChatSession{}, err
	}
	s.AssetID = assetID.String
	s.AssetName = assetName.String
	s.DatabaseName = dbName.String
	s.SchemaName = schemaName.String
	s.ModelID = modelID.String
	s.MessagesJSON = json.RawMessage(msgsRaw.String)
	if len(s.MessagesJSON) == 0 {
		s.MessagesJSON = json.RawMessage("[]")
	}
	return s, nil
}

func (s *Store) ListAIChatSessions(ctx context.Context, userID, assetID, query string, limit int) ([]AIChatSession, error) {
	if limit <= 0 || limit > 100 {
		limit = 50
	}
	conds := []string{"user_id = ?"}
	args := []any{userID}
	if strings.TrimSpace(assetID) != "" {
		conds = append(conds, "asset_id = ?")
		args = append(args, strings.TrimSpace(assetID))
	}
	if q := strings.TrimSpace(query); q != "" {
		conds = append(conds, "LOWER(title) LIKE ?")
		args = append(args, "%"+strings.ToLower(q)+"%")
	}
	args = append(args, limit)
	sqlText := `SELECT id, user_id, username, title, asset_id, asset_name, database_name, schema_name, model_id, messages_json, updated_ms, created_ms
		 FROM ai_chat_session WHERE ` + strings.Join(conds, " AND ") + ` ORDER BY updated_ms DESC LIMIT ?`
	rows, err := s.queryRows(ctx, sqlText, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]AIChatSession, 0)
	for rows.Next() {
		item, err := scanAIChatSession(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, item)
	}
	return out, rows.Err()
}

func (s *Store) GetAIChatSession(ctx context.Context, id string) (AIChatSession, error) {
	item, err := scanAIChatSession(s.queryRow(ctx,
		`SELECT id, user_id, username, title, asset_id, asset_name, database_name, schema_name, model_id, messages_json, updated_ms, created_ms
		 FROM ai_chat_session WHERE id = ?`, id))
	if errors.Is(err, sql.ErrNoRows) {
		return AIChatSession{}, ErrNotFound
	}
	return item, err
}

func (s *Store) UpsertAIChatSession(ctx context.Context, sess AIChatSession) (AIChatSession, error) {
	now := time.Now().UnixMilli()
	if sess.ID == "" {
		sess.ID = NewUUIDv7()
	}
	if len(sess.MessagesJSON) == 0 {
		sess.MessagesJSON = json.RawMessage("[]")
	}
	if sess.Title == "" {
		sess.Title = "未命名对话"
	}
	sess.UpdatedMs = now
	existing, err := s.GetAIChatSession(ctx, sess.ID)
	if errors.Is(err, ErrNotFound) {
		sess.CreatedMs = now
		_, err = s.execWrite(ctx,
			`INSERT INTO ai_chat_session (id, user_id, username, title, asset_id, asset_name, database_name, schema_name, model_id, messages_json, updated_ms, created_ms)
			 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
			sess.ID, sess.UserID, sess.Username, sess.Title, sess.AssetID, sess.AssetName,
			sess.DatabaseName, sess.SchemaName, sess.ModelID, string(sess.MessagesJSON),
			sess.UpdatedMs, sess.CreatedMs,
		)
		return sess, err
	}
	if err != nil {
		return AIChatSession{}, err
	}
	sess.CreatedMs = existing.CreatedMs
	_, err = s.execWrite(ctx,
		`UPDATE ai_chat_session
		 SET title = ?, asset_id = ?, asset_name = ?, database_name = ?, schema_name = ?, model_id = ?, messages_json = ?, updated_ms = ?
		 WHERE id = ? AND user_id = ?`,
		sess.Title, sess.AssetID, sess.AssetName, sess.DatabaseName, sess.SchemaName,
		sess.ModelID, string(sess.MessagesJSON), sess.UpdatedMs, sess.ID, sess.UserID,
	)
	return sess, err
}

func (s *Store) DeleteAIChatSession(ctx context.Context, id, userID string) error {
	_, err := s.execWrite(ctx, "DELETE FROM ai_chat_session WHERE id = ? AND user_id = ?", id, userID)
	return err
}

func (s *Store) CreateAIChatAudit(ctx context.Context, rec AIChatAudit) (AIChatAudit, error) {
	if rec.ID == "" {
		rec.ID = NewUUIDv7()
	}
	if rec.CreatedMs == 0 {
		rec.CreatedMs = time.Now().UnixMilli()
	}
	_, err := s.execWrite(ctx,
		`INSERT INTO ai_chat_audit (id, user_id, username, model_id, model_name, asset_id, asset_name, mode, status, fallback_from, redacted_count, est_prompt_tokens, est_output_tokens, elapsed_ms, created_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		rec.ID, rec.UserID, rec.Username, rec.ModelID, rec.ModelName, rec.AssetID, rec.AssetName,
		rec.Mode, rec.Status, rec.FallbackFrom, rec.RedactedCount, rec.EstPromptTokens,
		rec.EstOutputTokens, rec.ElapsedMs, rec.CreatedMs,
	)
	return rec, err
}

func (s *Store) ListAIChatAudits(ctx context.Context, limit int) ([]AIChatAudit, error) {
	if limit <= 0 || limit > 500 {
		limit = 200
	}
	rows, err := s.queryRows(ctx,
		`SELECT id, user_id, username, model_id, model_name, asset_id, asset_name, mode, status, fallback_from, redacted_count, est_prompt_tokens, est_output_tokens, elapsed_ms, created_ms
		 FROM ai_chat_audit ORDER BY created_ms DESC LIMIT ?`, limit)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]AIChatAudit, 0)
	for rows.Next() {
		var r AIChatAudit
		var modelID, modelName, assetID, assetName, fbFrom sql.NullString
		if err := rows.Scan(
			&r.ID, &r.UserID, &r.Username, &modelID, &modelName, &assetID, &assetName,
			&r.Mode, &r.Status, &fbFrom, &r.RedactedCount, &r.EstPromptTokens,
			&r.EstOutputTokens, &r.ElapsedMs, &r.CreatedMs,
		); err != nil {
			return nil, err
		}
		r.ModelID = modelID.String
		r.ModelName = modelName.String
		r.AssetID = assetID.String
		r.AssetName = assetName.String
		r.FallbackFrom = fbFrom.String
		out = append(out, r)
	}
	return out, rows.Err()
}

func (s *Store) CountUserAICallsSince(ctx context.Context, userID string, sinceMs int64) (int, error) {
	var cnt int
	err := s.queryRow(ctx, "SELECT COUNT(*) FROM ai_chat_audit WHERE user_id = ? AND created_ms >= ?", userID, sinceMs).Scan(&cnt)
	return cnt, err
}
