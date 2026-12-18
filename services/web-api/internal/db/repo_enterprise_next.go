package db

import (
	"context"
	"database/sql"
	"encoding/json"
	"errors"
	"time"
)

func (s *Store) ListERModelProjects(ctx context.Context) ([]ERModelProject, error) {
	rows, err := s.queryRows(ctx,
		`SELECT id, model_name, driver_key, database_name, schema_name, description, version_no, model_json, created_by, created_ms, updated_ms
		 FROM er_model_project ORDER BY updated_ms DESC`)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]ERModelProject, 0)
	for rows.Next() {
		p, err := scanERModelProject(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, p)
	}
	return out, rows.Err()
}

func (s *Store) GetERModelProject(ctx context.Context, id string) (ERModelProject, error) {
	p, err := scanERModelProject(s.queryRow(ctx,
		`SELECT id, model_name, driver_key, database_name, schema_name, description, version_no, model_json, created_by, created_ms, updated_ms
		 FROM er_model_project WHERE id = ?`, id))
	if errors.Is(err, sql.ErrNoRows) {
		return ERModelProject{}, ErrNotFound
	}
	return p, err
}

func scanERModelProject(row interface{ Scan(...any) error }) (ERModelProject, error) {
	var p ERModelProject
	var dbName, schemaName, desc, modelRaw sql.NullString
	if err := row.Scan(
		&p.ID, &p.ModelName, &p.DriverKey, &dbName, &schemaName, &desc,
		&p.VersionNo, &modelRaw, &p.CreatedBy, &p.CreatedMs, &p.UpdatedMs,
	); err != nil {
		return ERModelProject{}, err
	}
	p.DatabaseName = dbName.String
	p.SchemaName = schemaName.String
	p.Description = desc.String
	p.ModelJSON = json.RawMessage(modelRaw.String)
	if len(p.ModelJSON) == 0 {
		p.ModelJSON = json.RawMessage(`{"tables":[]}`)
	}
	return p, nil
}

func (s *Store) SaveERModelProject(ctx context.Context, p ERModelProject, note string) (ERModelProject, error) {
	now := time.Now().UnixMilli()
	if p.ID == "" {
		p.ID = NewUUIDv7()
	}
	if len(p.ModelJSON) == 0 {
		p.ModelJSON = json.RawMessage(`{"tables":[]}`)
	}
	var existing ERModelProject
	err := func() error {
		var e error
		existing, e = s.GetERModelProject(ctx, p.ID)
		return e
	}()
	if errors.Is(err, ErrNotFound) {
		if p.VersionNo <= 0 {
			p.VersionNo = 1
		}
		p.CreatedMs = now
		p.UpdatedMs = now
		if _, err := s.execWrite(ctx,
			`INSERT INTO er_model_project (id, model_name, driver_key, database_name, schema_name, description, version_no, model_json, created_by, created_ms, updated_ms)
			 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
			p.ID, p.ModelName, p.DriverKey, p.DatabaseName, p.SchemaName, p.Description,
			p.VersionNo, string(p.ModelJSON), p.CreatedBy, p.CreatedMs, p.UpdatedMs); err != nil {
			return ERModelProject{}, err
		}
	} else if err != nil {
		return ERModelProject{}, err
	} else {
		p.VersionNo = existing.VersionNo + 1
		p.CreatedBy = existing.CreatedBy
		p.CreatedMs = existing.CreatedMs
		p.UpdatedMs = now
		if _, err := s.execWrite(ctx,
			`UPDATE er_model_project SET model_name = ?, driver_key = ?, database_name = ?, schema_name = ?, description = ?, version_no = ?, model_json = ?, updated_ms = ? WHERE id = ?`,
			p.ModelName, p.DriverKey, p.DatabaseName, p.SchemaName, p.Description,
			p.VersionNo, string(p.ModelJSON), p.UpdatedMs, p.ID); err != nil {
			return ERModelProject{}, err
		}
	}

	snapID := NewUUIDv7()
	if note == "" {
		note = "保存模型快照"
	}
	_, _ = s.execWrite(ctx,
		`INSERT INTO er_model_snapshot (id, model_id, version_no, note, model_json, created_by, created_ms) VALUES (?, ?, ?, ?, ?, ?, ?)`,
		snapID, p.ID, p.VersionNo, note, string(p.ModelJSON), p.CreatedBy, now)
	return p, nil
}

func (s *Store) DeleteERModelProject(ctx context.Context, id string) error {
	_, _ = s.execWrite(ctx, `DELETE FROM er_model_snapshot WHERE model_id = ?`, id)
	_, err := s.execWrite(ctx, `DELETE FROM er_model_project WHERE id = ?`, id)
	return err
}

func (s *Store) ListERModelSnapshots(ctx context.Context, modelID string) ([]ERModelSnapshot, error) {
	rows, err := s.queryRows(ctx,
		`SELECT id, model_id, version_no, note, model_json, created_by, created_ms
		 FROM er_model_snapshot WHERE model_id = ? ORDER BY version_no DESC`, modelID)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]ERModelSnapshot, 0)
	for rows.Next() {
		var sn ERModelSnapshot
		var note, raw sql.NullString
		if err := rows.Scan(&sn.ID, &sn.ModelID, &sn.VersionNo, &note, &raw, &sn.CreatedBy, &sn.CreatedMs); err != nil {
			return nil, err
		}
		sn.Note = note.String
		sn.ModelJSON = json.RawMessage(raw.String)
		out = append(out, sn)
	}
	return out, rows.Err()
}

func (s *Store) RecordOrgSyncRun(ctx context.Context, run OrgSyncRun) (OrgSyncRun, error) {
	if run.ID == "" {
		run.ID = NewUUIDv7()
	}
	if run.CreatedMs == 0 {
		run.CreatedMs = time.Now().UnixMilli()
	}
	_, err := s.execWrite(ctx,
		`INSERT INTO org_sync_run (id, provider, trigger_mode, total_fetched, created_users, updated_users, disabled_users, revoked_grants, revoked_sessions, status, detail, actor_username, created_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		run.ID, run.Provider, run.TriggerMode, run.TotalFetched, run.CreatedUsers, run.UpdatedUsers,
		run.DisabledUsers, run.RevokedGrants, run.RevokedSessions, run.Status, run.Detail, run.ActorUsername, run.CreatedMs)
	return run, err
}

func (s *Store) ListOrgSyncRuns(ctx context.Context, limit int) ([]OrgSyncRun, error) {
	if limit <= 0 || limit > 200 {
		limit = 30
	}
	rows, err := s.queryRows(ctx,
		`SELECT id, provider, trigger_mode, total_fetched, created_users, updated_users, disabled_users, revoked_grants, revoked_sessions, status, detail, actor_username, created_ms
		 FROM org_sync_run ORDER BY created_ms DESC LIMIT ?`, limit)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]OrgSyncRun, 0)
	for rows.Next() {
		var r OrgSyncRun
		var detail sql.NullString
		if err := rows.Scan(&r.ID, &r.Provider, &r.TriggerMode, &r.TotalFetched, &r.CreatedUsers, &r.UpdatedUsers,
			&r.DisabledUsers, &r.RevokedGrants, &r.RevokedSessions, &r.Status, &detail, &r.ActorUsername, &r.CreatedMs); err != nil {
			return nil, err
		}
		r.Detail = detail.String
		out = append(out, r)
	}
	return out, rows.Err()
}

// RevokeAllUserAccessForOffboard disables a user, removes all DB grants, and ends active JIT sessions.
func (s *Store) RevokeAllUserAccessForOffboard(ctx context.Context, userID string) (revokedGrants int, revokedSessions int, err error) {
	now := time.Now().UnixMilli()
	if _, err = s.execWrite(ctx, `UPDATE sys_user SET is_active = 0, updated_ms = ? WHERE id = ?`, now, userID); err != nil {
		return 0, 0, err
	}
	if res, gErr := s.execWrite(ctx, `DELETE FROM user_asset_grant WHERE user_id = ?`, userID); gErr == nil {
		if n, nErr := res.RowsAffected(); nErr == nil {
			revokedGrants = int(n)
		}
	}
	if res, sErr := s.execWrite(ctx, `UPDATE break_glass_session SET session_state = 'revoked', ended_ms = ? WHERE user_id = ? AND session_state = 'active'`, now, userID); sErr == nil {
		if n, nErr := res.RowsAffected(); nErr == nil {
			revokedSessions = int(n)
		}
	}
	return revokedGrants, revokedSessions, nil
}

func (s *Store) RecordJITRevocation(ctx context.Context, item JITRevocationLog) (JITRevocationLog, error) {
	if item.ID == "" {
		item.ID = NewUUIDv7()
	}
	if item.RevokedMs == 0 {
		item.RevokedMs = time.Now().UnixMilli()
	}
	_, err := s.execWrite(ctx,
		`INSERT INTO jit_revocation_log (id, session_id, session_no, user_id, username, asset_id, asset_name, reason, killed_sessions, kill_details, revoked_by, revoked_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		item.ID, item.SessionID, item.SessionNo, item.UserID, item.Username, item.AssetID,
		item.AssetName, item.Reason, item.KilledSessions, item.KillDetails, item.RevokedBy, item.RevokedMs)
	return item, err
}

func (s *Store) ListJITRevocations(ctx context.Context, limit int) ([]JITRevocationLog, error) {
	if limit <= 0 || limit > 200 {
		limit = 50
	}
	rows, err := s.queryRows(ctx,
		`SELECT id, session_id, session_no, user_id, username, asset_id, asset_name, reason, killed_sessions, kill_details, revoked_by, revoked_ms
		 FROM jit_revocation_log ORDER BY revoked_ms DESC LIMIT ?`, limit)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]JITRevocationLog, 0)
	for rows.Next() {
		var r JITRevocationLog
		var assetName, reason, killDetails sql.NullString
		if err := rows.Scan(&r.ID, &r.SessionID, &r.SessionNo, &r.UserID, &r.Username, &r.AssetID,
			&assetName, &reason, &r.KilledSessions, &killDetails, &r.RevokedBy, &r.RevokedMs); err != nil {
			return nil, err
		}
		r.AssetName = assetName.String
		r.Reason = reason.String
		r.KillDetails = killDetails.String
		out = append(out, r)
	}
	return out, rows.Err()
}

func (s *Store) SaveAIOpsIncidentReport(ctx context.Context, rep AIOpsIncidentReport) (AIOpsIncidentReport, error) {
	if rep.ID == "" {
		rep.ID = NewUUIDv7()
	}
	if rep.CreatedMs == 0 {
		rep.CreatedMs = time.Now().UnixMilli()
	}
	if len(rep.RootCausesJSON) == 0 {
		rep.RootCausesJSON = json.RawMessage(`[]`)
	}
	if len(rep.DraftsJSON) == 0 {
		rep.DraftsJSON = json.RawMessage(`[]`)
	}
	if len(rep.EvidenceJSON) == 0 {
		rep.EvidenceJSON = json.RawMessage(`{}`)
	}
	_, err := s.execWrite(ctx,
		`INSERT INTO aiops_incident_report (id, asset_id, asset_name, trigger_kind, severity, summary, root_causes_json, drafts_json, evidence_json, created_by, created_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		rep.ID, rep.AssetID, rep.AssetName, rep.TriggerKind, rep.Severity, rep.Summary,
		string(rep.RootCausesJSON), string(rep.DraftsJSON), string(rep.EvidenceJSON), rep.CreatedBy, rep.CreatedMs)
	return rep, err
}

func (s *Store) ListAIOpsIncidentReports(ctx context.Context, assetID string, limit int) ([]AIOpsIncidentReport, error) {
	if limit <= 0 || limit > 200 {
		limit = 30
	}
	var rows *sql.Rows
	var err error
	if assetID != "" {
		rows, err = s.queryRows(ctx,
			`SELECT id, asset_id, asset_name, trigger_kind, severity, summary, root_causes_json, drafts_json, evidence_json, created_by, created_ms
			 FROM aiops_incident_report WHERE asset_id = ? ORDER BY created_ms DESC LIMIT ?`, assetID, limit)
	} else {
		rows, err = s.queryRows(ctx,
			`SELECT id, asset_id, asset_name, trigger_kind, severity, summary, root_causes_json, drafts_json, evidence_json, created_by, created_ms
			 FROM aiops_incident_report ORDER BY created_ms DESC LIMIT ?`, limit)
	}
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]AIOpsIncidentReport, 0)
	for rows.Next() {
		var r AIOpsIncidentReport
		var assetName, rcRaw, dRaw, evRaw sql.NullString
		if err := rows.Scan(&r.ID, &r.AssetID, &assetName, &r.TriggerKind, &r.Severity, &r.Summary,
			&rcRaw, &dRaw, &evRaw, &r.CreatedBy, &r.CreatedMs); err != nil {
			return nil, err
		}
		r.AssetName = assetName.String
		r.RootCausesJSON = json.RawMessage(rcRaw.String)
		r.DraftsJSON = json.RawMessage(dRaw.String)
		r.EvidenceJSON = json.RawMessage(evRaw.String)
		out = append(out, r)
	}
	return out, rows.Err()
}
