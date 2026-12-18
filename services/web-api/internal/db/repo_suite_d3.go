package db

import (
	"context"
	"crypto/rand"
	"database/sql"
	"encoding/hex"
	"encoding/json"
	"errors"
	"time"
)

func randomHexToken(nBytes int) string {
	b := make([]byte, nBytes)
	_, _ = rand.Read(b)
	return hex.EncodeToString(b)
}

// ListBIReports returns parameterized BI reports visible to userID (owned or shared).
func (s *Store) ListBIReports(ctx context.Context, userID string) ([]BIReport, error) {
	q := `SELECT id, report_name, description, asset_id, database_name, schema_name, sql_text, params_json, chart_kind, chart_config_json, refresh_sec, is_shared, share_token, created_by, created_ms, updated_ms
	      FROM bi_report WHERE created_by = ? OR is_shared = 1 ORDER BY updated_ms DESC`
	rows, err := s.queryRows(ctx, q, userID)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]BIReport, 0)
	for rows.Next() {
		r, sErr := scanBIReport(rows)
		if sErr != nil {
			return nil, sErr
		}
		out = append(out, r)
	}
	return out, rows.Err()
}

// GetBIReportByID returns a BI report by ID.
func (s *Store) GetBIReportByID(ctx context.Context, id string) (BIReport, error) {
	r, err := scanBIReport(s.queryRow(ctx,
		`SELECT id, report_name, description, asset_id, database_name, schema_name, sql_text, params_json, chart_kind, chart_config_json, refresh_sec, is_shared, share_token, created_by, created_ms, updated_ms
		 FROM bi_report WHERE id = ?`, id))
	if errors.Is(err, sql.ErrNoRows) {
		return BIReport{}, ErrNotFound
	}
	return r, err
}

// GetBIReportByShareToken returns a shared BI report by token.
func (s *Store) GetBIReportByShareToken(ctx context.Context, token string) (BIReport, error) {
	r, err := scanBIReport(s.queryRow(ctx,
		`SELECT id, report_name, description, asset_id, database_name, schema_name, sql_text, params_json, chart_kind, chart_config_json, refresh_sec, is_shared, share_token, created_by, created_ms, updated_ms
		 FROM bi_report WHERE share_token = ? AND is_shared = 1`, token))
	if errors.Is(err, sql.ErrNoRows) {
		return BIReport{}, ErrNotFound
	}
	return r, err
}

func scanBIReport(row interface{ Scan(...any) error }) (BIReport, error) {
	var r BIReport
	var desc, dbName, schemaName, paramsRaw, cfgRaw, shareTok sql.NullString
	var shared int
	if err := row.Scan(
		&r.ID, &r.ReportName, &desc, &r.AssetID, &dbName, &schemaName, &r.SQLText,
		&paramsRaw, &r.ChartKind, &cfgRaw, &r.RefreshSec, &shared, &shareTok,
		&r.CreatedBy, &r.CreatedMs, &r.UpdatedMs,
	); err != nil {
		return BIReport{}, err
	}
	r.Description = desc.String
	r.DatabaseName = dbName.String
	r.SchemaName = schemaName.String
	r.ParamsJSON = json.RawMessage(paramsRaw.String)
	r.ChartConfigJSON = json.RawMessage(cfgRaw.String)
	r.IsShared = shared == 1
	r.ShareToken = shareTok.String
	return r, nil
}

// SaveBIReport creates or updates a BI report.
func (s *Store) SaveBIReport(ctx context.Context, r BIReport) (BIReport, error) {
	now := time.Now().UnixMilli()
	if r.ChartKind == "" {
		r.ChartKind = "bar"
	}
	if r.IsShared && r.ShareToken == "" {
		r.ShareToken = "bir_" + randomHexToken(12)
	}
	if r.ID == "" {
		r.ID = NewUUIDv7()
		r.CreatedMs = now
		r.UpdatedMs = now
		_, err := s.execWrite(ctx,
			`INSERT INTO bi_report (id, report_name, description, asset_id, database_name, schema_name, sql_text, params_json, chart_kind, chart_config_json, refresh_sec, is_shared, share_token, created_by, created_ms, updated_ms)
			 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
			r.ID, r.ReportName, nullStr(r.Description), r.AssetID, nullStr(r.DatabaseName), nullStr(r.SchemaName),
			r.SQLText, rawJSONOr(r.ParamsJSON, "[]"), r.ChartKind, rawJSONOr(r.ChartConfigJSON, "{}"),
			r.RefreshSec, boolToSmallInt(r.IsShared), nullStr(r.ShareToken), r.CreatedBy, r.CreatedMs, r.UpdatedMs,
		)
		return r, err
	}
	r.UpdatedMs = now
	res, err := s.execWrite(ctx,
		`UPDATE bi_report SET report_name = ?, description = ?, asset_id = ?, database_name = ?, schema_name = ?, sql_text = ?, params_json = ?, chart_kind = ?, chart_config_json = ?, refresh_sec = ?, is_shared = ?, share_token = ?, updated_ms = ?
		 WHERE id = ?`,
		r.ReportName, nullStr(r.Description), r.AssetID, nullStr(r.DatabaseName), nullStr(r.SchemaName),
		r.SQLText, rawJSONOr(r.ParamsJSON, "[]"), r.ChartKind, rawJSONOr(r.ChartConfigJSON, "{}"),
		r.RefreshSec, boolToSmallInt(r.IsShared), nullStr(r.ShareToken), r.UpdatedMs, r.ID,
	)
	if err != nil {
		return BIReport{}, err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return BIReport{}, ErrNotFound
	}
	return r, nil
}

// DeleteBIReport removes a BI report.
func (s *Store) DeleteBIReport(ctx context.Context, id string) error {
	res, err := s.execWrite(ctx, "DELETE FROM bi_report WHERE id = ?", id)
	if err != nil {
		return err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return ErrNotFound
	}
	return nil
}

// CreateGuacSession inserts a new graphical bastion session record.
func (s *Store) CreateGuacSession(ctx context.Context, gs GuacSession) (GuacSession, error) {
	if gs.ID == "" {
		gs.ID = NewUUIDv7()
	}
	if gs.StartedMs == 0 {
		gs.StartedMs = time.Now().UnixMilli()
	}
	if gs.Status == "" {
		gs.Status = "active"
	}
	_, err := s.execWrite(ctx,
		`INSERT INTO guac_session (id, asset_id, asset_name, protocol, user_id, username, client_ip, sess_state, started_ms, ended_ms, bytes_in, bytes_out, close_reason)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		gs.ID, gs.AssetID, gs.AssetName, gs.Protocol, gs.UserID, gs.Username, nullStr(gs.ClientIP),
		gs.Status, gs.StartedMs, gs.EndedMs, gs.BytesIn, gs.BytesOut, nullStr(gs.CloseReason),
	)
	return gs, err
}

// EndGuacSession marks a graphical session closed or terminated with final byte counts.
func (s *Store) EndGuacSession(ctx context.Context, id, state, reason string, bytesIn, bytesOut int64) error {
	_, err := s.execWrite(ctx,
		`UPDATE guac_session SET sess_state = ?, ended_ms = ?, bytes_in = ?, bytes_out = ?, close_reason = ? WHERE id = ?`,
		state, time.Now().UnixMilli(), bytesIn, bytesOut, nullStr(reason), id,
	)
	return err
}

// ListGuacSessions lists recent graphical bastion sessions.
func (s *Store) ListGuacSessions(ctx context.Context, limit int) ([]GuacSession, error) {
	if limit <= 0 || limit > 200 {
		limit = 50
	}
	q := `SELECT id, asset_id, asset_name, protocol, user_id, username, client_ip, sess_state, started_ms, ended_ms, bytes_in, bytes_out, close_reason
	      FROM guac_session ORDER BY started_ms DESC` + s.dialect.paginateSQL(limit, 0)
	rows, err := s.queryRows(ctx, q)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]GuacSession, 0)
	for rows.Next() {
		var gs GuacSession
		var ip, reason sql.NullString
		if err := rows.Scan(&gs.ID, &gs.AssetID, &gs.AssetName, &gs.Protocol, &gs.UserID, &gs.Username, &ip, &gs.Status, &gs.StartedMs, &gs.EndedMs, &gs.BytesIn, &gs.BytesOut, &reason); err != nil {
			return nil, err
		}
		gs.ClientIP = ip.String
		gs.CloseReason = reason.String
		out = append(out, gs)
	}
	return out, rows.Err()
}

// ListBackupDrillPlans lists all automated backup recovery drill plans.
func (s *Store) ListBackupDrillPlans(ctx context.Context) ([]BackupDrillPlan, error) {
	rows, err := s.queryRows(ctx,
		`SELECT id, plan_name, source_asset_id, target_asset_id, source_db, source_schema, drill_kind, verify_sql, min_expected_rows, interval_hours, enabled, last_run_ms, last_state, last_rto_ms, next_due_ms, created_ms, updated_ms
		 FROM backup_drill_plan ORDER BY created_ms DESC`)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]BackupDrillPlan, 0)
	for rows.Next() {
		p, sErr := scanBackupDrillPlan(rows)
		if sErr != nil {
			return nil, sErr
		}
		out = append(out, p)
	}
	return out, rows.Err()
}

// GetBackupDrillPlanByID returns a single backup drill plan.
func (s *Store) GetBackupDrillPlanByID(ctx context.Context, id string) (BackupDrillPlan, error) {
	p, err := scanBackupDrillPlan(s.queryRow(ctx,
		`SELECT id, plan_name, source_asset_id, target_asset_id, source_db, source_schema, drill_kind, verify_sql, min_expected_rows, interval_hours, enabled, last_run_ms, last_state, last_rto_ms, next_due_ms, created_ms, updated_ms
		 FROM backup_drill_plan WHERE id = ?`, id))
	if errors.Is(err, sql.ErrNoRows) {
		return BackupDrillPlan{}, ErrNotFound
	}
	return p, err
}

func scanBackupDrillPlan(row interface{ Scan(...any) error }) (BackupDrillPlan, error) {
	var p BackupDrillPlan
	var targetID, srcDB, srcSchema, verifySQL, lastState sql.NullString
	var enabled int
	if err := row.Scan(
		&p.ID, &p.PlanName, &p.SourceAssetID, &targetID, &srcDB, &srcSchema, &p.DrillKind,
		&verifySQL, &p.MinExpectedRows, &p.IntervalHours, &enabled,
		&p.LastRunMs, &lastState, &p.LastRtoMs, &p.NextDueMs, &p.CreatedMs, &p.UpdatedMs,
	); err != nil {
		return BackupDrillPlan{}, err
	}
	p.TargetAssetID = targetID.String
	p.SourceDB = srcDB.String
	p.SourceSchema = srcSchema.String
	p.VerifySQL = verifySQL.String
	p.LastState = lastState.String
	p.Enabled = enabled == 1
	return p, nil
}

// SaveBackupDrillPlan creates or updates a backup drill plan.
func (s *Store) SaveBackupDrillPlan(ctx context.Context, p BackupDrillPlan) (BackupDrillPlan, error) {
	now := time.Now().UnixMilli()
	if p.DrillKind == "" {
		if p.TargetAssetID != "" {
			p.DrillKind = "target_asset"
		} else {
			p.DrillKind = "sandbox_sqlite"
		}
	}
	if p.IntervalHours <= 0 {
		p.IntervalHours = 24
	}
	if p.ID == "" {
		p.ID = NewUUIDv7()
		p.CreatedMs = now
		p.UpdatedMs = now
		if p.NextDueMs <= 0 {
			p.NextDueMs = now + int64(p.IntervalHours)*3600*1000
		}
		_, err := s.execWrite(ctx,
			`INSERT INTO backup_drill_plan (id, plan_name, source_asset_id, target_asset_id, source_db, source_schema, drill_kind, verify_sql, min_expected_rows, interval_hours, enabled, last_run_ms, last_state, last_rto_ms, next_due_ms, created_ms, updated_ms)
			 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
			p.ID, p.PlanName, p.SourceAssetID, nullStr(p.TargetAssetID), nullStr(p.SourceDB), nullStr(p.SourceSchema),
			p.DrillKind, nullStr(p.VerifySQL), p.MinExpectedRows, p.IntervalHours, boolToSmallInt(p.Enabled),
			p.LastRunMs, nullStr(p.LastState), p.LastRtoMs, p.NextDueMs, p.CreatedMs, p.UpdatedMs,
		)
		return p, err
	}
	p.UpdatedMs = now
	if p.NextDueMs <= 0 {
		base := p.LastRunMs
		if base <= 0 {
			base = now
		}
		p.NextDueMs = base + int64(p.IntervalHours)*3600*1000
	}
	res, err := s.execWrite(ctx,
		`UPDATE backup_drill_plan SET plan_name = ?, source_asset_id = ?, target_asset_id = ?, source_db = ?, source_schema = ?, drill_kind = ?, verify_sql = ?, min_expected_rows = ?, interval_hours = ?, enabled = ?, last_run_ms = ?, last_state = ?, last_rto_ms = ?, next_due_ms = ?, updated_ms = ?
		 WHERE id = ?`,
		p.PlanName, p.SourceAssetID, nullStr(p.TargetAssetID), nullStr(p.SourceDB), nullStr(p.SourceSchema),
		p.DrillKind, nullStr(p.VerifySQL), p.MinExpectedRows, p.IntervalHours, boolToSmallInt(p.Enabled),
		p.LastRunMs, nullStr(p.LastState), p.LastRtoMs, p.NextDueMs, p.UpdatedMs, p.ID,
	)
	if err != nil {
		return BackupDrillPlan{}, err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return BackupDrillPlan{}, ErrNotFound
	}
	return p, nil
}

// DeleteBackupDrillPlan deletes a backup drill plan by ID.
func (s *Store) DeleteBackupDrillPlan(ctx context.Context, id string) error {
	res, err := s.execWrite(ctx, "DELETE FROM backup_drill_plan WHERE id = ?", id)
	if err != nil {
		return err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return ErrNotFound
	}
	return nil
}

// CreateBackupDrillRun appends an immutable backup drill execution run record.
func (s *Store) CreateBackupDrillRun(ctx context.Context, run BackupDrillRun) (BackupDrillRun, error) {
	if run.ID == "" {
		run.ID = NewUUIDv7()
	}
	if run.StartedMs == 0 {
		run.StartedMs = time.Now().UnixMilli()
	}
	if run.FinishedMs == 0 {
		run.FinishedMs = time.Now().UnixMilli()
	}
	_, err := s.execWrite(ctx,
		`INSERT INTO backup_drill_run (id, plan_id, plan_name, source_asset_id, target_asset_id, run_state, restore_ms, verify_ms, rto_ms, tables_restored, rows_verified, triggered_by, summary, report_json, started_ms, finished_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		run.ID, run.PlanID, run.PlanName, run.SourceAssetID, nullStr(run.TargetAssetID), run.RunState,
		run.RestoreMs, run.VerifyMs, run.RtoMs, run.TablesRestored, run.RowsVerified, run.TriggeredBy,
		nullStr(run.Summary), rawJSONOr(run.ReportJSON, "{}"), run.StartedMs, run.FinishedMs,
	)
	return run, err
}

// ListBackupDrillRuns returns recent backup recovery drill execution proofs.
func (s *Store) ListBackupDrillRuns(ctx context.Context, planID string, limit int) ([]BackupDrillRun, error) {
	if limit <= 0 || limit > 200 {
		limit = 50
	}
	q := `SELECT id, plan_id, plan_name, source_asset_id, target_asset_id, run_state, restore_ms, verify_ms, rto_ms, tables_restored, rows_verified, triggered_by, summary, report_json, started_ms, finished_ms
	      FROM backup_drill_run`
	var args []any
	if planID != "" {
		q += " WHERE plan_id = ?"
		args = append(args, planID)
	}
	q += " ORDER BY started_ms DESC" + s.dialect.paginateSQL(limit, 0)
	rows, err := s.queryRows(ctx, q, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]BackupDrillRun, 0)
	for rows.Next() {
		var r BackupDrillRun
		var targetID, summary, reportRaw sql.NullString
		if err := rows.Scan(
			&r.ID, &r.PlanID, &r.PlanName, &r.SourceAssetID, &targetID, &r.RunState,
			&r.RestoreMs, &r.VerifyMs, &r.RtoMs, &r.TablesRestored, &r.RowsVerified,
			&r.TriggeredBy, &summary, &reportRaw, &r.StartedMs, &r.FinishedMs,
		); err != nil {
			return nil, err
		}
		r.TargetAssetID = targetID.String
		r.Summary = summary.String
		r.ReportJSON = json.RawMessage(reportRaw.String)
		out = append(out, r)
	}
	return out, rows.Err()
}
