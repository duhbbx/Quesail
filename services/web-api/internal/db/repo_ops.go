package db

import (
	"context"
	"crypto/sha256"
	"database/sql"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"strings"
	"time"
)

// SaveInspectSchedule creates or updates a health inspection cron schedule.
func (s *Store) SaveInspectSchedule(ctx context.Context, sc InspectSchedule) (InspectSchedule, error) {
	now := time.Now().UnixMilli()
	if sc.ID == "" {
		sc.ID = NewUUIDv7()
		sc.CreatedMs = now
		_, err := s.execWrite(ctx,
			`INSERT INTO inspect_schedule (id, asset_id, cron_expr, is_enabled, webhook_url, last_run_ms, created_ms)
			 VALUES (?, ?, ?, ?, ?, ?, ?)`,
			sc.ID, sc.AssetID, sc.CronExpr, boolToSmallInt(sc.IsEnabled), nullStr(sc.WebhookURL), sc.LastRunMs, sc.CreatedMs,
		)
		return sc, err
	}
	res, err := s.execWrite(ctx,
		`UPDATE inspect_schedule SET asset_id = ?, cron_expr = ?, is_enabled = ?, webhook_url = ? WHERE id = ?`,
		sc.AssetID, sc.CronExpr, boolToSmallInt(sc.IsEnabled), nullStr(sc.WebhookURL), sc.ID,
	)
	if err != nil {
		return InspectSchedule{}, err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		sc.CreatedMs = now
		_, err = s.execWrite(ctx,
			`INSERT INTO inspect_schedule (id, asset_id, cron_expr, is_enabled, webhook_url, last_run_ms, created_ms)
			 VALUES (?, ?, ?, ?, ?, ?, ?)`,
			sc.ID, sc.AssetID, sc.CronExpr, boolToSmallInt(sc.IsEnabled), nullStr(sc.WebhookURL), sc.LastRunMs, sc.CreatedMs,
		)
		return sc, err
	}
	return sc, nil
}

// UpdateInspectScheduleLastRun updates last_run_ms after a scheduled trigger.
func (s *Store) UpdateInspectScheduleLastRun(ctx context.Context, scheduleID string, runMs int64) error {
	_, err := s.execWrite(ctx, "UPDATE inspect_schedule SET last_run_ms = ? WHERE id = ?", runMs, scheduleID)
	return err
}

// ListInspectSchedules lists all inspection schedules (optionally only enabled ones).
func (s *Store) ListInspectSchedules(ctx context.Context, enabledOnly bool) ([]InspectSchedule, error) {
	q := "SELECT id, asset_id, cron_expr, is_enabled, webhook_url, last_run_ms, created_ms FROM inspect_schedule"
	if enabledOnly {
		q += " WHERE is_enabled = 1"
	}
	q += " ORDER BY created_ms DESC"
	rows, err := s.queryRows(ctx, q)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]InspectSchedule, 0)
	for rows.Next() {
		var sc InspectSchedule
		var enabled int
		var webhook sql.NullString
		if err := rows.Scan(&sc.ID, &sc.AssetID, &sc.CronExpr, &enabled, &webhook, &sc.LastRunMs, &sc.CreatedMs); err != nil {
			return nil, err
		}
		sc.IsEnabled = enabled == 1
		sc.WebhookURL = webhook.String
		out = append(out, sc)
	}
	return out, rows.Err()
}

// CreateInspectReport stores a completed database health inspection report.
func (s *Store) CreateInspectReport(ctx context.Context, r InspectReport) (InspectReport, error) {
	if r.ID == "" {
		r.ID = NewUUIDv7()
	}
	if r.CapturedMs == 0 {
		r.CapturedMs = time.Now().UnixMilli()
	}
	_, err := s.execWrite(ctx,
		`INSERT INTO inspect_report (id, asset_id, schedule_id, score, summary_txt, report_json, triggered_by, captured_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?)`,
		r.ID, r.AssetID, nullStr(r.ScheduleID), r.Score, r.SummaryTxt, rawJSONOr(r.ReportJSON, "{}"), r.TriggeredBy, r.CapturedMs,
	)
	return r, err
}

// ListInspectReports lists historical inspection reports ordered newest-first.
func (s *Store) ListInspectReports(ctx context.Context, assetID string, limit, offset int) ([]InspectReport, error) {
	q := "SELECT id, asset_id, schedule_id, score, summary_txt, report_json, triggered_by, captured_ms FROM inspect_report"
	var args []any
	if assetID != "" {
		q += " WHERE asset_id = ?"
		args = append(args, assetID)
	}
	q += " ORDER BY captured_ms DESC" + s.dialect.paginateSQL(limit, offset)
	rows, err := s.queryRows(ctx, q, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]InspectReport, 0)
	for rows.Next() {
		var r InspectReport
		var schedID sql.NullString
		var repRaw string
		if err := rows.Scan(&r.ID, &r.AssetID, &schedID, &r.Score, &r.SummaryTxt, &repRaw, &r.TriggeredBy, &r.CapturedMs); err != nil {
			return nil, err
		}
		r.ScheduleID = schedID.String
		r.ReportJSON = json.RawMessage(repRaw)
		out = append(out, r)
	}
	return out, rows.Err()
}

// ComputeAuditRowHash computes a deterministic SHA-256 tamper-evident hash over all immutable fields of an audit log row.
func ComputeAuditRowHash(a AuditLog) string {
	detailStr := rawJSONOr(a.DetailJSON, "{}")
	canonical := fmt.Sprintf("%d|%s|%s|%s|%s|%s|%s|%s|%s|%s|%s|%s|%d",
		a.ChainSeq,
		a.PrevHash,
		a.ID,
		a.UserID,
		a.Username,
		a.AssetID,
		a.EnvTier,
		a.OpKind,
		a.OpAction,
		a.RiskLevel,
		a.ClientIP,
		detailStr,
		a.CreatedMs,
	)
	sum := sha256.Sum256([]byte(canonical))
	return hex.EncodeToString(sum[:])
}

// AppendAuditLog inserts an immutable, hash-chained audit log entry (append-only).
func (s *Store) AppendAuditLog(ctx context.Context, a AuditLog) (AuditLog, error) {
	if a.ID == "" {
		a.ID = NewUUIDv7()
	}
	if a.CreatedMs == 0 {
		a.CreatedMs = time.Now().UnixMilli()
	}
	if a.RiskLevel == "" {
		a.RiskLevel = "low"
	}
	detailStr := rawJSONOr(a.DetailJSON, "{}")
	a.DetailJSON = json.RawMessage(detailStr)

	err := s.withWriteTx(ctx, func(tx *sql.Tx) error {
		if s.dialect == DialectPostgreSQL {
			_, _ = tx.ExecContext(ctx, "LOCK TABLE audit_log IN SHARE ROW EXCLUSIVE MODE")
		}
		var lastSeq int64
		var lastHash sql.NullString
		tailQ := s.dialect.Rebind("SELECT COALESCE(chain_seq, 0), COALESCE(row_hash, '') FROM audit_log WHERE chain_seq > 0 ORDER BY chain_seq DESC LIMIT 1")
		if s.dialect == DialectOracle {
			tailQ = s.dialect.Rebind("SELECT COALESCE(chain_seq, 0), COALESCE(row_hash, '') FROM audit_log WHERE chain_seq > 0 ORDER BY chain_seq DESC FETCH NEXT 1 ROWS ONLY")
		}
		if err := tx.QueryRowContext(ctx, tailQ).Scan(&lastSeq, &lastHash); err != nil && !errors.Is(err, sql.ErrNoRows) {
			return err
		}
		a.ChainSeq = lastSeq + 1
		if lastSeq > 0 && strings.TrimSpace(lastHash.String) != "" {
			a.PrevHash = strings.TrimSpace(lastHash.String)
		} else {
			a.PrevHash = "GENESIS"
		}
		a.RowHash = ComputeAuditRowHash(a)

		insQ := s.dialect.Rebind(
			`INSERT INTO audit_log (id, user_id, username, asset_id, env_tier, op_kind, op_action, risk_level, client_ip, detail_json, created_ms, chain_seq, prev_hash, row_hash)
			 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		)
		_, err := tx.ExecContext(ctx, insQ,
			a.ID, nullStr(a.UserID), a.Username, nullStr(a.AssetID), nullStr(a.EnvTier),
			a.OpKind, a.OpAction, a.RiskLevel, nullStr(a.ClientIP), detailStr, a.CreatedMs,
			a.ChainSeq, a.PrevHash, a.RowHash,
		)
		return err
	})
	return a, err
}

// VerifyAuditChain checks the monotonic sequence, prev_hash linkage, and SHA-256 row_hash of hash-chained audit_log rows.
func (s *Store) VerifyAuditChain(ctx context.Context, limit int) (AuditChainVerifyReport, error) {
	if limit <= 0 || limit > 100000 {
		limit = 50000
	}
	rep := AuditChainVerifyReport{
		Valid:         true,
		BrokenEntries: make([]AuditChainBrokenEntry, 0),
		VerifiedAtMs:  time.Now().UnixMilli(),
	}
	if err := s.queryRow(ctx, "SELECT COUNT(*) FROM audit_log WHERE chain_seq IS NULL OR chain_seq = 0").Scan(&rep.LegacyRows); err != nil {
		return rep, err
	}
	q := "SELECT id, user_id, username, asset_id, env_tier, op_kind, op_action, risk_level, client_ip, detail_json, created_ms, COALESCE(chain_seq, 0), COALESCE(prev_hash, ''), COALESCE(row_hash, '') FROM audit_log WHERE chain_seq > 0 ORDER BY chain_seq ASC" + s.dialect.paginateSQL(limit, 0)
	rows, err := s.queryRows(ctx, q)
	if err != nil {
		return rep, err
	}
	defer rows.Close()

	var prevSeq int64
	var prevHash string
	for rows.Next() {
		var a AuditLog
		var userID, assetID, envTier, clientIP sql.NullString
		var detailRaw string
		if err := rows.Scan(&a.ID, &userID, &a.Username, &assetID, &envTier, &a.OpKind, &a.OpAction, &a.RiskLevel, &clientIP, &detailRaw, &a.CreatedMs, &a.ChainSeq, &a.PrevHash, &a.RowHash); err != nil {
			return rep, err
		}
		a.UserID = userID.String
		a.AssetID = assetID.String
		a.EnvTier = envTier.String
		a.ClientIP = clientIP.String
		a.DetailJSON = json.RawMessage(detailRaw)

		if rep.CheckedRows == 0 {
			rep.FirstSeq = a.ChainSeq
			if a.ChainSeq == 1 && a.PrevHash != "GENESIS" {
				rep.Valid = false
				rep.BrokenEntries = append(rep.BrokenEntries, AuditChainBrokenEntry{
					ID:           a.ID,
					ChainSeq:     a.ChainSeq,
					Reason:       "genesis_prev_hash_mismatch",
					ExpectedHash: "GENESIS",
					ActualHash:   a.PrevHash,
				})
			}
		} else {
			if a.ChainSeq != prevSeq+1 {
				rep.Valid = false
				rep.BrokenEntries = append(rep.BrokenEntries, AuditChainBrokenEntry{
					ID:       a.ID,
					ChainSeq: a.ChainSeq,
					Reason:   fmt.Sprintf("chain_seq_gap: expected %d got %d", prevSeq+1, a.ChainSeq),
				})
			}
			if a.PrevHash != prevHash {
				rep.Valid = false
				rep.BrokenEntries = append(rep.BrokenEntries, AuditChainBrokenEntry{
					ID:           a.ID,
					ChainSeq:     a.ChainSeq,
					Reason:       "prev_hash_mismatch",
					ExpectedHash: prevHash,
					ActualHash:   a.PrevHash,
				})
			}
		}
		expectedRowHash := ComputeAuditRowHash(a)
		if a.RowHash != expectedRowHash {
			rep.Valid = false
			rep.BrokenEntries = append(rep.BrokenEntries, AuditChainBrokenEntry{
				ID:           a.ID,
				ChainSeq:     a.ChainSeq,
				Reason:       "row_hash_tampered",
				ExpectedHash: expectedRowHash,
				ActualHash:   a.RowHash,
			})
		}

		rep.CheckedRows++
		rep.LastSeq = a.ChainSeq
		rep.LastRowHash = a.RowHash
		prevSeq = a.ChainSeq
		prevHash = a.RowHash
	}
	return rep, rows.Err()
}

// AuditFilter defines non-CLOB indexed search predicates for audit_log.
type AuditFilter struct {
	UserID    string
	Username  string
	AssetID   string
	OpKind    string
	RiskLevel string
	ClientIP  string
	FromMs    int64
	ToMs      int64
	Limit     int
	Offset    int
}

// ListAuditLogs searches immutable audit log entries.
func (s *Store) ListAuditLogs(ctx context.Context, f AuditFilter) ([]AuditLog, error) {
	var conds []string
	var args []any
	if f.UserID != "" {
		conds = append(conds, "user_id = ?")
		args = append(args, f.UserID)
	}
	if f.Username != "" {
		conds = append(conds, "username = ?")
		args = append(args, f.Username)
	}
	if f.AssetID != "" {
		conds = append(conds, "asset_id = ?")
		args = append(args, f.AssetID)
	}
	if f.OpKind != "" {
		conds = append(conds, "op_kind = ?")
		args = append(args, f.OpKind)
	}
	if f.RiskLevel != "" {
		conds = append(conds, "risk_level = ?")
		args = append(args, f.RiskLevel)
	}
	if f.ClientIP != "" {
		conds = append(conds, "client_ip = ?")
		args = append(args, f.ClientIP)
	}
	if f.FromMs > 0 {
		conds = append(conds, "created_ms >= ?")
		args = append(args, f.FromMs)
	}
	if f.ToMs > 0 {
		conds = append(conds, "created_ms <= ?")
		args = append(args, f.ToMs)
	}
	q := "SELECT id, user_id, username, asset_id, env_tier, op_kind, op_action, risk_level, client_ip, detail_json, created_ms, COALESCE(chain_seq, 0), COALESCE(prev_hash, ''), COALESCE(row_hash, '') FROM audit_log"
	if len(conds) > 0 {
		q += " WHERE " + strings.Join(conds, " AND ")
	}
	q += " ORDER BY created_ms DESC" + s.dialect.paginateSQL(f.Limit, f.Offset)

	rows, err := s.queryRows(ctx, q, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]AuditLog, 0)
	for rows.Next() {
		var a AuditLog
		var userID, assetID, envTier, clientIP sql.NullString
		var detailRaw string
		if err := rows.Scan(&a.ID, &userID, &a.Username, &assetID, &envTier, &a.OpKind, &a.OpAction, &a.RiskLevel, &clientIP, &detailRaw, &a.CreatedMs, &a.ChainSeq, &a.PrevHash, &a.RowHash); err != nil {
			return nil, err
		}
		a.UserID = userID.String
		a.AssetID = assetID.String
		a.EnvTier = envTier.String
		a.ClientIP = clientIP.String
		a.DetailJSON = json.RawMessage(detailRaw)
		out = append(out, a)
	}
	return out, rows.Err()
}

// CreateSSHRecording inserts a new ssh_recording index entry.
func (s *Store) CreateSSHRecording(ctx context.Context, r SSHRecording) (SSHRecording, error) {
	if r.ID == "" {
		r.ID = NewUUIDv7()
	}
	_, err := s.execWrite(ctx,
		`INSERT INTO ssh_recording (id, asset_id, user_id, env_tier, storage_key, file_bytes, duration_ms, truncated, started_ms, ended_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		r.ID, r.AssetID, r.UserID, r.EnvTier, r.StorageKey, r.FileBytes, r.DurationMs, boolToSmallInt(r.Truncated), r.StartedMs, r.EndedMs,
	)
	return r, err
}

// GetSSHRecording returns an SSH recording index entry by ID.
func (s *Store) GetSSHRecording(ctx context.Context, id string) (SSHRecording, error) {
	var r SSHRecording
	var trunc int
	err := s.queryRow(ctx,
		"SELECT id, asset_id, user_id, env_tier, storage_key, file_bytes, duration_ms, truncated, started_ms, ended_ms FROM ssh_recording WHERE id = ?",
		id,
	).Scan(&r.ID, &r.AssetID, &r.UserID, &r.EnvTier, &r.StorageKey, &r.FileBytes, &r.DurationMs, &trunc, &r.StartedMs, &r.EndedMs)
	if errors.Is(err, sql.ErrNoRows) {
		return SSHRecording{}, ErrNotFound
	}
	if err != nil {
		return SSHRecording{}, err
	}
	r.Truncated = trunc == 1
	return r, nil
}

// ListSSHRecordings returns SSH recordings optionally filtered by assetID.
func (s *Store) ListSSHRecordings(ctx context.Context, assetID string, limit, offset int) ([]SSHRecording, error) {
	q := "SELECT id, asset_id, user_id, env_tier, storage_key, file_bytes, duration_ms, truncated, started_ms, ended_ms FROM ssh_recording"
	var args []any
	if assetID != "" {
		q += " WHERE asset_id = ?"
		args = append(args, assetID)
	}
	q += " ORDER BY started_ms DESC" + s.dialect.paginateSQL(limit, offset)
	rows, err := s.queryRows(ctx, q, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]SSHRecording, 0)
	for rows.Next() {
		var r SSHRecording
		var trunc int
		if err := rows.Scan(&r.ID, &r.AssetID, &r.UserID, &r.EnvTier, &r.StorageKey, &r.FileBytes, &r.DurationMs, &trunc, &r.StartedMs, &r.EndedMs); err != nil {
			return nil, err
		}
		r.Truncated = trunc == 1
		out = append(out, r)
	}
	return out, rows.Err()
}

// DeleteExpiredSSHRecordings deletes recording metadata older than cutoffMs and returns removed storage keys.
func (s *Store) DeleteExpiredSSHRecordings(ctx context.Context, cutoffMs int64) ([]string, error) {
	rows, err := s.queryRows(ctx, "SELECT id, storage_key FROM ssh_recording WHERE ended_ms > 0 AND ended_ms < ?", cutoffMs)
	if err != nil {
		return nil, err
	}
	var ids []string
	var keys []string
	for rows.Next() {
		var id, key string
		if err := rows.Scan(&id, &key); err != nil {
			_ = rows.Close()
			return nil, err
		}
		ids = append(ids, id)
		keys = append(keys, key)
	}
	_ = rows.Close()
	if len(ids) == 0 {
		return nil, nil
	}
	for _, id := range ids {
		if _, err := s.execWrite(ctx, "DELETE FROM ssh_recording WHERE id = ?", id); err != nil {
			return keys, err
		}
	}
	return keys, nil
}
