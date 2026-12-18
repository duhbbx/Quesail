package db

import (
	"context"
	"database/sql"
	"encoding/json"
	"errors"
	"strings"
	"time"
)

const assetSelectCols = `id, project_id, asset_name, asset_kind, driver_key, env_tier, host, port, db_name, username, secret_blob, read_only, rec_enabled, network_zone_id, jump_profile_id, created_ms, updated_ms`

func scanAsset(row interface{ Scan(...any) error }) (Asset, error) {
	var a Asset
	var dbName, username, secretBlob, netZone, jumpProf sql.NullString
	var ro int
	err := row.Scan(
		&a.ID, &a.ProjectID, &a.AssetName, &a.AssetKind, &a.DriverKey, &a.EnvTier,
		&a.Host, &a.Port, &dbName, &username, &secretBlob, &ro, &a.RecEnabled,
		&netZone, &jumpProf, &a.CreatedMs, &a.UpdatedMs,
	)
	if err != nil {
		return Asset{}, err
	}
	a.DBName = dbName.String
	a.Username = username.String
	a.SecretBlob = secretBlob.String
	a.HasSecret = secretBlob.Valid && secretBlob.String != ""
	a.ReadOnly = ro == 1
	a.NetworkZoneID = netZone.String
	a.JumpProfileID = jumpProf.String
	return a, nil
}

// CreateAsset inserts a new data_asset.
func (s *Store) CreateAsset(ctx context.Context, a Asset) (Asset, error) {
	if a.ID == "" {
		a.ID = NewUUIDv7()
	}
	now := time.Now().UnixMilli()
	a.CreatedMs = now
	a.UpdatedMs = now
	_, err := s.execWrite(ctx,
		`INSERT INTO data_asset (id, project_id, asset_name, asset_kind, driver_key, env_tier, host, port, db_name, username, secret_blob, read_only, rec_enabled, network_zone_id, jump_profile_id, created_ms, updated_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		a.ID, a.ProjectID, a.AssetName, a.AssetKind, a.DriverKey, a.EnvTier,
		a.Host, a.Port, nullStr(a.DBName), nullStr(a.Username), nullStr(a.SecretBlob),
		boolToSmallInt(a.ReadOnly), a.RecEnabled, nullStr(a.NetworkZoneID), nullStr(a.JumpProfileID),
		a.CreatedMs, a.UpdatedMs,
	)
	a.HasSecret = a.SecretBlob != ""
	return a, err
}

// SetAssetHideEndpoint upserts the endpoint visibility setting for an asset in asset_privacy.
func (s *Store) SetAssetHideEndpoint(ctx context.Context, assetID string, hide bool) error {
	now := time.Now().UnixMilli()
	hideInt := boolToSmallInt(hide)
	return s.withWriteTx(ctx, func(tx *sql.Tx) error {
		var existing string
		err := tx.QueryRowContext(ctx, s.dialect.Rebind("SELECT asset_id FROM asset_privacy WHERE asset_id = ?"), assetID).Scan(&existing)
		if err == nil {
			_, err = tx.ExecContext(ctx, s.dialect.Rebind("UPDATE asset_privacy SET hide_endpoint = ?, updated_ms = ? WHERE asset_id = ?"), hideInt, now, assetID)
			return err
		}
		if !errors.Is(err, sql.ErrNoRows) {
			return err
		}
		_, err = tx.ExecContext(ctx, s.dialect.Rebind("INSERT INTO asset_privacy (asset_id, hide_endpoint, updated_ms) VALUES (?, ?, ?)"), assetID, hideInt, now)
		return err
	})
}

// GetAssetPrivacyMap returns a map of assetID -> hideEndpoint for the provided asset IDs.
func (s *Store) GetAssetPrivacyMap(ctx context.Context, assetIDs []string) (map[string]bool, error) {
	out := make(map[string]bool, len(assetIDs))
	if len(assetIDs) == 0 {
		return out, nil
	}
	const batchSize = 500
	for start := 0; start < len(assetIDs); start += batchSize {
		end := start + batchSize
		if end > len(assetIDs) {
			end = len(assetIDs)
		}
		batch := assetIDs[start:end]
		ph := make([]string, len(batch))
		args := make([]any, len(batch))
		for i, id := range batch {
			ph[i] = "?"
			args[i] = id
		}
		rows, err := s.queryRows(ctx, "SELECT asset_id, hide_endpoint FROM asset_privacy WHERE asset_id IN ("+strings.Join(ph, ",")+")", args...)
		if err != nil {
			return nil, err
		}
		for rows.Next() {
			var id string
			var hide int
			if err := rows.Scan(&id, &hide); err != nil {
				_ = rows.Close()
				return nil, err
			}
			out[id] = hide == 1
		}
		if err := rows.Err(); err != nil {
			_ = rows.Close()
			return nil, err
		}
		_ = rows.Close()
	}
	return out, nil
}

// GetAssetByID fetches an asset by ID and hydrates its HideEndpoint setting.
func (s *Store) GetAssetByID(ctx context.Context, id string) (Asset, error) {
	a, err := scanAsset(s.queryRow(ctx, "SELECT "+assetSelectCols+" FROM data_asset WHERE id = ?", id))
	if errors.Is(err, sql.ErrNoRows) {
		return Asset{}, ErrNotFound
	}
	if err != nil {
		return Asset{}, err
	}
	priv, err := s.GetAssetPrivacyMap(ctx, []string{a.ID})
	if err != nil {
		return Asset{}, err
	}
	a.HideEndpoint = priv[a.ID]
	return a, nil
}

// ListAssets returns assets optionally filtered by project IDs and hydrates HideEndpoint settings.
func (s *Store) ListAssets(ctx context.Context, projectIDs []string, envTier string) ([]Asset, error) {
	var conds []string
	var args []any
	if len(projectIDs) > 0 {
		ph := make([]string, len(projectIDs))
		for i, id := range projectIDs {
			ph[i] = "?"
			args = append(args, id)
		}
		conds = append(conds, "project_id IN ("+strings.Join(ph, ",")+")")
	}
	if envTier != "" {
		conds = append(conds, "env_tier = ?")
		args = append(args, envTier)
	}
	q := "SELECT " + assetSelectCols + " FROM data_asset"
	if len(conds) > 0 {
		q += " WHERE " + strings.Join(conds, " AND ")
	}
	q += " ORDER BY created_ms DESC"
	rows, err := s.queryRows(ctx, q, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]Asset, 0)
	ids := make([]string, 0)
	for rows.Next() {
		a, err := scanAsset(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, a)
		ids = append(ids, a.ID)
	}
	if err := rows.Err(); err != nil {
		return nil, err
	}
	priv, err := s.GetAssetPrivacyMap(ctx, ids)
	if err != nil {
		return nil, err
	}
	for i := range out {
		out[i].HideEndpoint = priv[out[i].ID]
	}
	return out, nil
}

// ListAssetsByIDs returns assets matching the given IDs and hydrates HideEndpoint settings.
func (s *Store) ListAssetsByIDs(ctx context.Context, ids []string, envTier string) ([]Asset, error) {
	if len(ids) == 0 {
		return []Asset{}, nil
	}
	ph := make([]string, len(ids))
	args := make([]any, 0, len(ids)+1)
	for i, id := range ids {
		ph[i] = "?"
		args = append(args, id)
	}
	conds := []string{"id IN (" + strings.Join(ph, ",") + ")"}
	if envTier != "" {
		conds = append(conds, "env_tier = ?")
		args = append(args, envTier)
	}
	q := "SELECT " + assetSelectCols + " FROM data_asset WHERE " + strings.Join(conds, " AND ") + " ORDER BY created_ms DESC"
	rows, err := s.queryRows(ctx, q, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]Asset, 0, len(ids))
	outIDs := make([]string, 0, len(ids))
	for rows.Next() {
		a, err := scanAsset(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, a)
		outIDs = append(outIDs, a.ID)
	}
	if err := rows.Err(); err != nil {
		return nil, err
	}
	priv, err := s.GetAssetPrivacyMap(ctx, outIDs)
	if err != nil {
		return nil, err
	}
	for i := range out {
		out[i].HideEndpoint = priv[out[i].ID]
	}
	return out, nil
}

// UpdateAsset updates an asset's metadata and secret_blob.
func (s *Store) UpdateAsset(ctx context.Context, a Asset) error {
	a.UpdatedMs = time.Now().UnixMilli()
	res, err := s.execWrite(ctx,
		`UPDATE data_asset SET asset_name = ?, asset_kind = ?, driver_key = ?, env_tier = ?, host = ?, port = ?, db_name = ?, username = ?, secret_blob = ?, read_only = ?, rec_enabled = ?, network_zone_id = ?, jump_profile_id = ?, updated_ms = ?
		 WHERE id = ?`,
		a.AssetName, a.AssetKind, a.DriverKey, a.EnvTier, a.Host, a.Port,
		nullStr(a.DBName), nullStr(a.Username), nullStr(a.SecretBlob),
		boolToSmallInt(a.ReadOnly), a.RecEnabled, nullStr(a.NetworkZoneID), nullStr(a.JumpProfileID),
		a.UpdatedMs, a.ID,
	)
	if err != nil {
		return err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return ErrNotFound
	}
	return nil
}

// DeleteAsset removes an asset, its grants, and its privacy record by ID.
func (s *Store) DeleteAsset(ctx context.Context, id string) error {
	return s.withWriteTx(ctx, func(tx *sql.Tx) error {
		_, _ = tx.ExecContext(ctx, s.dialect.Rebind("DELETE FROM user_asset_grant WHERE asset_id = ?"), id)
		_, _ = tx.ExecContext(ctx, s.dialect.Rebind("DELETE FROM asset_privacy WHERE asset_id = ?"), id)
		res, err := tx.ExecContext(ctx, s.dialect.Rebind("DELETE FROM data_asset WHERE id = ?"), id)
		if err != nil {
			return err
		}
		if n, _ := res.RowsAffected(); n == 0 {
			return ErrNotFound
		}
		return nil
	})
}

// ListEnvPolicies returns all environment tier policies.
func (s *Store) ListEnvPolicies(ctx context.Context) ([]EnvPolicy, error) {
	rows, err := s.queryRows(ctx,
		"SELECT id, env_tier, watermark_on, watermark_text, require_ticket, allow_direct_ddl, ssh_rec_default, export_row_cap, policy_json, updated_ms FROM env_policy ORDER BY env_tier ASC")
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]EnvPolicy, 0)
	for rows.Next() {
		p, err := scanEnvPolicy(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, p)
	}
	return out, rows.Err()
}

func scanEnvPolicy(row interface{ Scan(...any) error }) (EnvPolicy, error) {
	var p EnvPolicy
	var wm, reqTkt, allowDDL, sshRec int
	var wmTxt sql.NullString
	var polRaw string
	if err := row.Scan(&p.ID, &p.EnvTier, &wm, &wmTxt, &reqTkt, &allowDDL, &sshRec, &p.ExportRowCap, &polRaw, &p.UpdatedMs); err != nil {
		return EnvPolicy{}, err
	}
	p.WatermarkOn = wm == 1
	p.WatermarkText = wmTxt.String
	p.RequireTicket = reqTkt == 1
	p.AllowDirectDDL = allowDDL == 1
	p.SSHRecDefault = sshRec == 1
	p.PolicyJSON = json.RawMessage(polRaw)
	return p, nil
}

// GetEnvPolicy returns the policy for a given tier, falling back to test/dev defaults if staging.
func (s *Store) GetEnvPolicy(ctx context.Context, envTier string) (EnvPolicy, error) {
	tier := strings.ToLower(strings.TrimSpace(envTier))
	if tier == "" || tier == "staging" {
		if tier == "staging" {
			tier = "test"
		} else {
			tier = "dev"
		}
	}
	p, err := scanEnvPolicy(s.queryRow(ctx,
		"SELECT id, env_tier, watermark_on, watermark_text, require_ticket, allow_direct_ddl, ssh_rec_default, export_row_cap, policy_json, updated_ms FROM env_policy WHERE env_tier = ?",
		tier))
	if errors.Is(err, sql.ErrNoRows) {
		return EnvPolicy{}, ErrNotFound
	}
	return p, err
}

// UpsertEnvPolicy updates or inserts an environment tier policy.
func (s *Store) UpsertEnvPolicy(ctx context.Context, p EnvPolicy) (EnvPolicy, error) {
	p.UpdatedMs = time.Now().UnixMilli()
	polStr := rawJSONOr(p.PolicyJSON, "{}")
	err := s.withWriteTx(ctx, func(tx *sql.Tx) error {
		var existingID string
		err := tx.QueryRowContext(ctx, s.dialect.Rebind("SELECT id FROM env_policy WHERE env_tier = ?"), p.EnvTier).Scan(&existingID)
		if err == nil {
			p.ID = existingID
			_, err = tx.ExecContext(ctx, s.dialect.Rebind(
				`UPDATE env_policy SET watermark_on = ?, watermark_text = ?, require_ticket = ?, allow_direct_ddl = ?, ssh_rec_default = ?, export_row_cap = ?, policy_json = ?, updated_ms = ? WHERE id = ?`,
			), boolToSmallInt(p.WatermarkOn), nullStr(p.WatermarkText), boolToSmallInt(p.RequireTicket),
				boolToSmallInt(p.AllowDirectDDL), boolToSmallInt(p.SSHRecDefault), p.ExportRowCap, polStr, p.UpdatedMs, p.ID)
			return err
		}
		if !errors.Is(err, sql.ErrNoRows) {
			return err
		}
		if p.ID == "" {
			p.ID = NewUUIDv7()
		}
		_, err = tx.ExecContext(ctx, s.dialect.Rebind(
			`INSERT INTO env_policy (id, env_tier, watermark_on, watermark_text, require_ticket, allow_direct_ddl, ssh_rec_default, export_row_cap, policy_json, updated_ms)
			 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		), p.ID, p.EnvTier, boolToSmallInt(p.WatermarkOn), nullStr(p.WatermarkText), boolToSmallInt(p.RequireTicket),
			boolToSmallInt(p.AllowDirectDDL), boolToSmallInt(p.SSHRecDefault), p.ExportRowCap, polStr, p.UpdatedMs)
		return err
	})
	return p, err
}

// ListSSHCmdRules returns all SSH command interception rules.
func (s *Store) ListSSHCmdRules(ctx context.Context) ([]SSHCmdRule, error) {
	rows, err := s.queryRows(ctx, "SELECT id, rule_name, pattern, env_tier, action_mode, is_enabled, remark FROM ssh_cmd_rule ORDER BY rule_name ASC")
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]SSHCmdRule, 0)
	for rows.Next() {
		var r SSHCmdRule
		var enabled int
		var remark sql.NullString
		if err := rows.Scan(&r.ID, &r.RuleName, &r.Pattern, &r.EnvTier, &r.ActionMode, &enabled, &remark); err != nil {
			return nil, err
		}
		r.IsEnabled = enabled == 1
		r.Remark = remark.String
		out = append(out, r)
	}
	return out, rows.Err()
}

// SaveSSHCmdRule creates or updates an ssh_cmd_rule.
func (s *Store) SaveSSHCmdRule(ctx context.Context, r SSHCmdRule) (SSHCmdRule, error) {
	if r.ID == "" {
		r.ID = NewUUIDv7()
		_, err := s.execWrite(ctx,
			"INSERT INTO ssh_cmd_rule (id, rule_name, pattern, env_tier, action_mode, is_enabled, remark) VALUES (?, ?, ?, ?, ?, ?, ?)",
			r.ID, r.RuleName, r.Pattern, r.EnvTier, r.ActionMode, boolToSmallInt(r.IsEnabled), nullStr(r.Remark),
		)
		return r, err
	}
	res, err := s.execWrite(ctx,
		"UPDATE ssh_cmd_rule SET rule_name = ?, pattern = ?, env_tier = ?, action_mode = ?, is_enabled = ?, remark = ? WHERE id = ?",
		r.RuleName, r.Pattern, r.EnvTier, r.ActionMode, boolToSmallInt(r.IsEnabled), nullStr(r.Remark), r.ID,
	)
	if err != nil {
		return SSHCmdRule{}, err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		_, err = s.execWrite(ctx,
			"INSERT INTO ssh_cmd_rule (id, rule_name, pattern, env_tier, action_mode, is_enabled, remark) VALUES (?, ?, ?, ?, ?, ?, ?)",
			r.ID, r.RuleName, r.Pattern, r.EnvTier, r.ActionMode, boolToSmallInt(r.IsEnabled), nullStr(r.Remark),
		)
		return r, err
	}
	return r, nil
}

// SaveWorkflowDraft creates or updates a workflow_tpl and stores a draft version 0 or latest draft in workflow_ver.
func (s *Store) SaveWorkflowDraft(ctx context.Context, tpl WorkflowTemplate, graphJSON json.RawMessage, userID string) (WorkflowTemplate, WorkflowVersion, error) {
	now := time.Now().UnixMilli()
	var ver WorkflowVersion
	err := s.withWriteTx(ctx, func(tx *sql.Tx) error {
		if tpl.ID == "" {
			tpl.ID = NewUUIDv7()
			tpl.CreatedMs = now
			tpl.UpdatedMs = now
			if _, err := tx.ExecContext(ctx, s.dialect.Rebind(
				`INSERT INTO workflow_tpl (id, tpl_name, project_id, active_ver_id, is_enabled, match_json, created_ms, updated_ms)
				 VALUES (?, ?, ?, ?, ?, ?, ?, ?)`,
			), tpl.ID, tpl.TplName, nullStr(tpl.ProjectID), nullStr(tpl.ActiveVerID), boolToSmallInt(tpl.IsEnabled), rawJSONOr(tpl.MatchJSON, "{}"), tpl.CreatedMs, tpl.UpdatedMs); err != nil {
				return err
			}
		} else {
			tpl.UpdatedMs = now
			res, err := tx.ExecContext(ctx, s.dialect.Rebind(
				`UPDATE workflow_tpl SET tpl_name = ?, project_id = ?, is_enabled = ?, match_json = ?, updated_ms = ? WHERE id = ?`,
			), tpl.TplName, nullStr(tpl.ProjectID), boolToSmallInt(tpl.IsEnabled), rawJSONOr(tpl.MatchJSON, "{}"), tpl.UpdatedMs, tpl.ID)
			if err != nil {
				return err
			}
			if n, _ := res.RowsAffected(); n == 0 {
				return ErrNotFound
			}
		}

		// Store/update draft ver_num = 0 for unsaved edits, keeping published versions immutable (>0).
		var draftID string
		err := tx.QueryRowContext(ctx, s.dialect.Rebind("SELECT id FROM workflow_ver WHERE tpl_id = ? AND ver_num = 0"), tpl.ID).Scan(&draftID)
		ver = WorkflowVersion{
			ID:        draftID,
			TplID:     tpl.ID,
			VerNum:    0,
			GraphJSON: graphJSON,
			CreatedBy: userID,
			CreatedMs: now,
		}
		if err == nil {
			_, err = tx.ExecContext(ctx, s.dialect.Rebind("UPDATE workflow_ver SET graph_json = ?, created_by = ?, created_ms = ? WHERE id = ?"),
				string(graphJSON), userID, now, draftID)
			return err
		}
		if !errors.Is(err, sql.ErrNoRows) {
			return err
		}
		ver.ID = NewUUIDv7()
		_, err = tx.ExecContext(ctx, s.dialect.Rebind(
			"INSERT INTO workflow_ver (id, tpl_id, ver_num, graph_json, created_by, created_ms) VALUES (?, ?, ?, ?, ?, ?)",
		), ver.ID, ver.TplID, 0, string(graphJSON), ver.CreatedBy, ver.CreatedMs)
		return err
	})
	return tpl, ver, err
}

// PublishWorkflowVersion snapshots the provided (or current draft) graph as an immutable workflow_ver (>0)
// and sets workflow_tpl.active_ver_id.
func (s *Store) PublishWorkflowVersion(ctx context.Context, tplID string, graphJSON json.RawMessage, userID string) (WorkflowVersion, error) {
	now := time.Now().UnixMilli()
	var ver WorkflowVersion
	err := s.withWriteTx(ctx, func(tx *sql.Tx) error {
		var existing string
		if err := tx.QueryRowContext(ctx, s.dialect.Rebind("SELECT id FROM workflow_tpl WHERE id = ?"), tplID).Scan(&existing); err != nil {
			if errors.Is(err, sql.ErrNoRows) {
				return ErrNotFound
			}
			return err
		}
		if len(graphJSON) == 0 {
			var draftRaw string
			err := tx.QueryRowContext(ctx, s.dialect.Rebind("SELECT graph_json FROM workflow_ver WHERE tpl_id = ? AND ver_num = 0"), tplID).Scan(&draftRaw)
			if err != nil {
				return errors.New("no graph payload or draft found for workflow")
			}
			graphJSON = json.RawMessage(draftRaw)
		}
		var maxVer sql.NullInt64
		if err := tx.QueryRowContext(ctx, s.dialect.Rebind("SELECT MAX(ver_num) FROM workflow_ver WHERE tpl_id = ?"), tplID).Scan(&maxVer); err != nil {
			return err
		}
		nextVer := int(maxVer.Int64) + 1
		if nextVer <= 0 {
			nextVer = 1
		}
		ver = WorkflowVersion{
			ID:        NewUUIDv7(),
			TplID:     tplID,
			VerNum:    nextVer,
			GraphJSON: graphJSON,
			CreatedBy: userID,
			CreatedMs: now,
		}
		if _, err := tx.ExecContext(ctx, s.dialect.Rebind(
			"INSERT INTO workflow_ver (id, tpl_id, ver_num, graph_json, created_by, created_ms) VALUES (?, ?, ?, ?, ?, ?)",
		), ver.ID, ver.TplID, ver.VerNum, string(graphJSON), ver.CreatedBy, ver.CreatedMs); err != nil {
			return err
		}
		if _, err := tx.ExecContext(ctx, s.dialect.Rebind(
			"UPDATE workflow_tpl SET active_ver_id = ?, is_enabled = 1, updated_ms = ? WHERE id = ?",
		), ver.ID, now, tplID); err != nil {
			return err
		}
		return nil
	})
	return ver, err
}

// ListWorkflowTemplates returns all workflow templates.
func (s *Store) ListWorkflowTemplates(ctx context.Context) ([]WorkflowTemplate, error) {
	rows, err := s.queryRows(ctx, "SELECT id, tpl_name, project_id, active_ver_id, is_enabled, match_json, created_ms, updated_ms FROM workflow_tpl ORDER BY updated_ms DESC")
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]WorkflowTemplate, 0)
	for rows.Next() {
		var t WorkflowTemplate
		var projID, activeVer sql.NullString
		var enabled int
		var matchRaw string
		if err := rows.Scan(&t.ID, &t.TplName, &projID, &activeVer, &enabled, &matchRaw, &t.CreatedMs, &t.UpdatedMs); err != nil {
			return nil, err
		}
		t.ProjectID = projID.String
		t.ActiveVerID = activeVer.String
		t.IsEnabled = enabled == 1
		t.MatchJSON = json.RawMessage(matchRaw)
		out = append(out, t)
	}
	return out, rows.Err()
}

// GetWorkflowTemplate returns a workflow template by ID.
func (s *Store) GetWorkflowTemplate(ctx context.Context, tplID string) (WorkflowTemplate, error) {
	var t WorkflowTemplate
	var projID, activeVer sql.NullString
	var enabled int
	var matchRaw string
	err := s.queryRow(ctx, "SELECT id, tpl_name, project_id, active_ver_id, is_enabled, match_json, created_ms, updated_ms FROM workflow_tpl WHERE id = ?", tplID).
		Scan(&t.ID, &t.TplName, &projID, &activeVer, &enabled, &matchRaw, &t.CreatedMs, &t.UpdatedMs)
	if errors.Is(err, sql.ErrNoRows) {
		return WorkflowTemplate{}, ErrNotFound
	}
	if err != nil {
		return WorkflowTemplate{}, err
	}
	t.ProjectID = projID.String
	t.ActiveVerID = activeVer.String
	t.IsEnabled = enabled == 1
	t.MatchJSON = json.RawMessage(matchRaw)
	return t, nil
}

// GetWorkflowVersion returns an immutable workflow_ver by ID.
func (s *Store) GetWorkflowVersion(ctx context.Context, verID string) (WorkflowVersion, error) {
	var v WorkflowVersion
	var graphRaw string
	err := s.queryRow(ctx, "SELECT id, tpl_id, ver_num, graph_json, created_by, created_ms FROM workflow_ver WHERE id = ?", verID).
		Scan(&v.ID, &v.TplID, &v.VerNum, &graphRaw, &v.CreatedBy, &v.CreatedMs)
	if errors.Is(err, sql.ErrNoRows) {
		return WorkflowVersion{}, ErrNotFound
	}
	if err != nil {
		return WorkflowVersion{}, err
	}
	v.GraphJSON = json.RawMessage(graphRaw)
	return v, nil
}

// ListWorkflowPublishedVersions lists immutable published versions (ver_num > 0) for a workflow template.
func (s *Store) ListWorkflowPublishedVersions(ctx context.Context, tplID string) ([]WorkflowVersion, error) {
	rows, err := s.queryRows(ctx,
		"SELECT id, tpl_id, ver_num, graph_json, created_by, created_ms FROM workflow_ver WHERE tpl_id = ? AND ver_num > 0 ORDER BY ver_num DESC",
		tplID,
	)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := []WorkflowVersion{}
	for rows.Next() {
		var v WorkflowVersion
		var graphRaw string
		if err := rows.Scan(&v.ID, &v.TplID, &v.VerNum, &graphRaw, &v.CreatedBy, &v.CreatedMs); err != nil {
			return nil, err
		}
		v.GraphJSON = json.RawMessage(graphRaw)
		out = append(out, v)
	}
	return out, rows.Err()
}

// GetWorkflowDraftOrActiveVersion loads draft version (ver_num=0) first, or latest published version for a template.
func (s *Store) GetWorkflowDraftOrActiveVersion(ctx context.Context, tplID string) (WorkflowVersion, error) {
	var v WorkflowVersion
	var graphRaw string
	err := s.queryRow(ctx,
		"SELECT id, tpl_id, ver_num, graph_json, created_by, created_ms FROM workflow_ver WHERE tpl_id = ? ORDER BY CASE WHEN ver_num = 0 THEN 0 ELSE 1 END ASC, ver_num DESC"+s.dialect.paginateSQL(1, 0),
		tplID,
	).Scan(&v.ID, &v.TplID, &v.VerNum, &graphRaw, &v.CreatedBy, &v.CreatedMs)
	if errors.Is(err, sql.ErrNoRows) {
		return WorkflowVersion{}, ErrNotFound
	}
	if err != nil {
		return WorkflowVersion{}, err
	}
	v.GraphJSON = json.RawMessage(graphRaw)
	return v, nil
}

const ticketSelectCols = `id, ticket_no, ticket_kind, project_id, asset_id, env_tier, applicant_id, workflow_ver_id, cur_node_id, ticket_state, risk_level, title, payload_json, policy_json, rollback_sql, exec_log_json, sched_exec_ms, created_ms, updated_ms`

func scanTicket(row interface{ Scan(...any) error }) (Ticket, error) {
	var t Ticket
	var curNode, policyRaw, rollbackSQL, execLogRaw sql.NullString
	var payloadRaw string
	err := row.Scan(
		&t.ID, &t.TicketNo, &t.TicketKind, &t.ProjectID, &t.AssetID, &t.EnvTier,
		&t.ApplicantID, &t.WorkflowVerID, &curNode, &t.TicketState, &t.RiskLevel, &t.Title,
		&payloadRaw, &policyRaw, &rollbackSQL, &execLogRaw, &t.SchedExecMs, &t.CreatedMs, &t.UpdatedMs,
	)
	if err != nil {
		return Ticket{}, err
	}
	t.CurNodeID = curNode.String
	t.PayloadJSON = json.RawMessage(payloadRaw)
	if policyRaw.Valid && policyRaw.String != "" {
		t.PolicyJSON = json.RawMessage(policyRaw.String)
	}
	t.RollbackSQL = rollbackSQL.String
	if execLogRaw.Valid && execLogRaw.String != "" {
		t.ExecLogJSON = json.RawMessage(execLogRaw.String)
	}
	return t, nil
}

// CreateTicket inserts a new sql_ticket bound to an immutable workflow_ver_id.
func (s *Store) CreateTicket(ctx context.Context, t Ticket) (Ticket, error) {
	if t.ID == "" {
		t.ID = NewUUIDv7()
	}
	now := time.Now().UnixMilli()
	t.CreatedMs = now
	t.UpdatedMs = now
	if t.TicketNo == "" {
		t.TicketNo = "TKT-" + strings.ToUpper(t.ID[:8]+"-"+t.ID[24:])
	}
	_, err := s.execWrite(ctx,
		`INSERT INTO sql_ticket (id, ticket_no, ticket_kind, project_id, asset_id, env_tier, applicant_id, workflow_ver_id, cur_node_id, ticket_state, risk_level, title, payload_json, policy_json, rollback_sql, exec_log_json, sched_exec_ms, created_ms, updated_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		t.ID, t.TicketNo, t.TicketKind, t.ProjectID, t.AssetID, t.EnvTier, t.ApplicantID, t.WorkflowVerID,
		nullStr(t.CurNodeID), t.TicketState, t.RiskLevel, t.Title,
		rawJSONOr(t.PayloadJSON, "{}"), nullStr(string(t.PolicyJSON)), nullStr(t.RollbackSQL), nullStr(string(t.ExecLogJSON)),
		t.SchedExecMs, t.CreatedMs, t.UpdatedMs,
	)
	return t, err
}

// GetTicketByID fetches a ticket by ID.
func (s *Store) GetTicketByID(ctx context.Context, id string) (Ticket, error) {
	t, err := scanTicket(s.queryRow(ctx, "SELECT "+ticketSelectCols+" FROM sql_ticket WHERE id = ?", id))
	if errors.Is(err, sql.ErrNoRows) {
		return Ticket{}, ErrNotFound
	}
	return t, err
}

// TicketFilter filters ticket listing without touching CLOB columns.
type TicketFilter struct {
	ProjectIDs      []string
	VisibleToUserID string
	State           string
	Kind            string
	EnvTier         string
	ApplicantID     string
	Limit           int
	Offset          int
}

// ListTickets lists tickets matching the filter.
func (s *Store) ListTickets(ctx context.Context, f TicketFilter) ([]Ticket, error) {
	var conds []string
	var args []any
	if len(f.ProjectIDs) > 0 && f.VisibleToUserID != "" {
		ph := make([]string, len(f.ProjectIDs))
		for i, id := range f.ProjectIDs {
			ph[i] = "?"
			args = append(args, id)
		}
		conds = append(conds, "(project_id IN ("+strings.Join(ph, ",")+") OR applicant_id = ?)")
		args = append(args, f.VisibleToUserID)
	} else if f.VisibleToUserID != "" {
		conds = append(conds, "applicant_id = ?")
		args = append(args, f.VisibleToUserID)
	} else if len(f.ProjectIDs) > 0 {
		ph := make([]string, len(f.ProjectIDs))
		for i, id := range f.ProjectIDs {
			ph[i] = "?"
			args = append(args, id)
		}
		conds = append(conds, "project_id IN ("+strings.Join(ph, ",")+")")
	}
	if f.State != "" {
		conds = append(conds, "ticket_state = ?")
		args = append(args, f.State)
	}
	if f.Kind != "" {
		if strings.EqualFold(strings.TrimSpace(f.Kind), "sql_change") {
			conds = append(conds, "ticket_kind IN ('sql_change', 'ddl_change', 'dml_change')")
		} else {
			conds = append(conds, "ticket_kind = ?")
			args = append(args, f.Kind)
		}
	}
	if f.EnvTier != "" {
		conds = append(conds, "env_tier = ?")
		args = append(args, f.EnvTier)
	}
	if f.ApplicantID != "" {
		conds = append(conds, "applicant_id = ?")
		args = append(args, f.ApplicantID)
	}
	q := "SELECT " + ticketSelectCols + " FROM sql_ticket"
	if len(conds) > 0 {
		q += " WHERE " + strings.Join(conds, " AND ")
	}
	q += " ORDER BY created_ms DESC" + s.dialect.paginateSQL(f.Limit, f.Offset)

	rows, err := s.queryRows(ctx, q, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]Ticket, 0)
	for rows.Next() {
		t, err := scanTicket(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, t)
	}
	return out, rows.Err()
}

// UpdateTicketState updates current node, state, and execution logs.
func (s *Store) UpdateTicketState(ctx context.Context, ticketID, curNodeID, state string, execLog json.RawMessage) error {
	now := time.Now().UnixMilli()
	res, err := s.execWrite(ctx,
		`UPDATE sql_ticket SET cur_node_id = ?, ticket_state = ?, exec_log_json = ?, updated_ms = ? WHERE id = ?`,
		nullStr(curNodeID), state, nullStr(string(execLog)), now, ticketID,
	)
	if err != nil {
		return err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return ErrNotFound
	}
	return nil
}

// UpdateTicketPayload updates the serialized payload_json for an existing ticket.
func (s *Store) UpdateTicketPayload(ctx context.Context, ticketID string, payloadJSON json.RawMessage) error {
	now := time.Now().UnixMilli()
	res, err := s.execWrite(ctx,
		`UPDATE sql_ticket SET payload_json = ?, updated_ms = ? WHERE id = ?`,
		rawJSONOr(payloadJSON, "{}"), now, ticketID,
	)
	if err != nil {
		return err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return ErrNotFound
	}
	return nil
}

// AddTicketApproval appends a ticket approval/rejection/transfer/comment record.
func (s *Store) AddTicketApproval(ctx context.Context, a TicketApproval) (TicketApproval, error) {
	if a.ID == "" {
		a.ID = NewUUIDv7()
	}
	if a.DecidedMs == 0 {
		a.DecidedMs = time.Now().UnixMilli()
	}
	_, err := s.execWrite(ctx,
		`INSERT INTO ticket_approval (id, ticket_id, node_id, approver_id, decision, remark, decided_ms) VALUES (?, ?, ?, ?, ?, ?, ?)`,
		a.ID, a.TicketID, a.NodeID, a.ApproverID, a.Decision, nullStr(a.Remark), a.DecidedMs,
	)
	return a, err
}

// ListTicketApprovals returns chronological approval records for a ticket.
func (s *Store) ListTicketApprovals(ctx context.Context, ticketID string) ([]TicketApproval, error) {
	rows, err := s.queryRows(ctx,
		"SELECT id, ticket_id, node_id, approver_id, decision, remark, decided_ms FROM ticket_approval WHERE ticket_id = ? ORDER BY decided_ms ASC",
		ticketID)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]TicketApproval, 0)
	for rows.Next() {
		var a TicketApproval
		var remark sql.NullString
		if err := rows.Scan(&a.ID, &a.TicketID, &a.NodeID, &a.ApproverID, &a.Decision, &remark, &a.DecidedMs); err != nil {
			return nil, err
		}
		a.Remark = remark.String
		out = append(out, a)
	}
	return out, rows.Err()
}

// ListUnreadRejectedTicketIDs returns ticket IDs belonging to userID in 'rejected' state
// that have not yet been acknowledged in ticket_notification_ack.
func (s *Store) ListUnreadRejectedTicketIDs(ctx context.Context, userID string) ([]string, error) {
	if strings.TrimSpace(userID) == "" {
		return nil, nil
	}
	rows, err := s.queryRows(ctx,
		`SELECT t.id
		 FROM sql_ticket t
		 WHERE t.applicant_id = ?
		   AND t.ticket_state = 'rejected'
		   AND NOT EXISTS (
		     SELECT 1 FROM ticket_notification_ack a
		     WHERE a.user_id = ? AND a.ticket_id = t.id AND a.ack_state = 'rejected'
		   )
		 ORDER BY t.updated_ms DESC`,
		userID, userID,
	)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]string, 0)
	for rows.Next() {
		var id string
		if err := rows.Scan(&id); err != nil {
			return nil, err
		}
		out = append(out, id)
	}
	return out, rows.Err()
}

// AckTicketNotification records or updates an acknowledgement row for (userID, ticketID, ackState).
func (s *Store) AckTicketNotification(ctx context.Context, userID, ticketID, ackState string) error {
	if strings.TrimSpace(userID) == "" || strings.TrimSpace(ticketID) == "" {
		return nil
	}
	if strings.TrimSpace(ackState) == "" {
		ackState = "rejected"
	}
	now := time.Now().UnixMilli()
	return s.withWriteTx(ctx, func(tx *sql.Tx) error {
		var existing string
		err := tx.QueryRowContext(ctx,
			s.dialect.Rebind("SELECT user_id FROM ticket_notification_ack WHERE user_id = ? AND ticket_id = ? AND ack_state = ?"),
			userID, ticketID, ackState,
		).Scan(&existing)
		if err == nil {
			_, err = tx.ExecContext(ctx,
				s.dialect.Rebind("UPDATE ticket_notification_ack SET ack_ms = ? WHERE user_id = ? AND ticket_id = ? AND ack_state = ?"),
				now, userID, ticketID, ackState,
			)
			return err
		}
		if !errors.Is(err, sql.ErrNoRows) {
			return err
		}
		_, err = tx.ExecContext(ctx,
			s.dialect.Rebind("INSERT INTO ticket_notification_ack (user_id, ticket_id, ack_state, ack_ms) VALUES (?, ?, ?, ?)"),
			userID, ticketID, ackState, now,
		)
		return err
	})
}

// AckAllRejectedTickets marks all unread rejected tickets owned by userID as acknowledged.
func (s *Store) AckAllRejectedTickets(ctx context.Context, userID string) (int, error) {
	ids, err := s.ListUnreadRejectedTicketIDs(ctx, userID)
	if err != nil {
		return 0, err
	}
	if len(ids) == 0 {
		return 0, nil
	}
	now := time.Now().UnixMilli()
	err = s.withWriteTx(ctx, func(tx *sql.Tx) error {
		for _, id := range ids {
			var existing string
			qErr := tx.QueryRowContext(ctx,
				s.dialect.Rebind("SELECT user_id FROM ticket_notification_ack WHERE user_id = ? AND ticket_id = ? AND ack_state = ?"),
				userID, id, "rejected",
			).Scan(&existing)
			if qErr == nil {
				if _, uErr := tx.ExecContext(ctx,
					s.dialect.Rebind("UPDATE ticket_notification_ack SET ack_ms = ? WHERE user_id = ? AND ticket_id = ? AND ack_state = ?"),
					now, userID, id, "rejected",
				); uErr != nil {
					return uErr
				}
				continue
			}
			if !errors.Is(qErr, sql.ErrNoRows) {
				return qErr
			}
			if _, iErr := tx.ExecContext(ctx,
				s.dialect.Rebind("INSERT INTO ticket_notification_ack (user_id, ticket_id, ack_state, ack_ms) VALUES (?, ?, ?, ?)"),
				userID, id, "rejected", now,
			); iErr != nil {
				return iErr
			}
		}
		return nil
	})
	if err != nil {
		return 0, err
	}
	return len(ids), nil
}

// CreateUserNotification inserts one user_notification entry.
func (s *Store) CreateUserNotification(ctx context.Context, n UserNotification) (UserNotification, error) {
	if n.ID == "" {
		n.ID = NewUUIDv7()
	}
	if n.CreatedMs == 0 {
		n.CreatedMs = time.Now().UnixMilli()
	}
	if strings.TrimSpace(n.Severity) == "" {
		n.Severity = "info"
	}
	if strings.TrimSpace(n.Category) == "" {
		n.Category = "system"
	}
	if len([]rune(n.Title)) > 180 {
		n.Title = string([]rune(n.Title)[:180])
	}
	if len([]rune(n.Body)) > 950 {
		n.Body = string([]rune(n.Body)[:950])
	}
	_, err := s.execWrite(ctx,
		`INSERT INTO user_notification (id, user_id, category, severity, title, body, ref_kind, ref_id, is_read, created_ms, read_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		n.ID, n.UserID, n.Category, n.Severity, n.Title, nullStr(n.Body), nullStr(n.RefKind), nullStr(n.RefID),
		boolToSmallInt(n.IsRead), n.CreatedMs, n.ReadMs,
	)
	return n, err
}

// ListUserNotifications lists recent notifications for userID, optionally filtered by unreadOnly and category.
func (s *Store) ListUserNotifications(ctx context.Context, userID string, unreadOnly bool, category string, limit int) ([]UserNotification, error) {
	if strings.TrimSpace(userID) == "" {
		return []UserNotification{}, nil
	}
	if limit <= 0 || limit > 200 {
		limit = 50
	}
	conds := []string{"user_id = ?"}
	args := []any{userID}
	if unreadOnly {
		conds = append(conds, "is_read = 0")
	}
	if cat := strings.TrimSpace(category); cat != "" {
		if cat == "ticket" {
			conds = append(conds, "category LIKE 'ticket_%'")
		} else {
			conds = append(conds, "category = ?")
			args = append(args, cat)
		}
	}
	q := `SELECT id, user_id, category, severity, title, body, ref_kind, ref_id, is_read, created_ms, read_ms
		  FROM user_notification WHERE ` + strings.Join(conds, " AND ") + ` ORDER BY created_ms DESC` + s.dialect.paginateSQL(limit, 0)
	rows, err := s.queryRows(ctx, q, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]UserNotification, 0)
	for rows.Next() {
		var n UserNotification
		var body, refKind, refID sql.NullString
		var isReadInt int
		if err := rows.Scan(&n.ID, &n.UserID, &n.Category, &n.Severity, &n.Title, &body, &refKind, &refID, &isReadInt, &n.CreatedMs, &n.ReadMs); err != nil {
			return nil, err
		}
		n.Body = body.String
		n.RefKind = refKind.String
		n.RefID = refID.String
		n.IsRead = isReadInt != 0
		out = append(out, n)
	}
	return out, rows.Err()
}

// CountUnreadUserNotifications returns the unread notification count for userID.
func (s *Store) CountUnreadUserNotifications(ctx context.Context, userID string) (int, error) {
	if strings.TrimSpace(userID) == "" {
		return 0, nil
	}
	var cnt int
	err := s.queryRow(ctx, "SELECT COUNT(*) FROM user_notification WHERE user_id = ? AND is_read = 0", userID).Scan(&cnt)
	return cnt, err
}

// MarkUserNotificationsRead marks specified IDs (or all unread notifications when all is true) as read for userID.
func (s *Store) MarkUserNotificationsRead(ctx context.Context, userID string, ids []string, all bool) (int, error) {
	if strings.TrimSpace(userID) == "" {
		return 0, nil
	}
	now := time.Now().UnixMilli()
	if all || len(ids) == 0 {
		res, err := s.execWrite(ctx,
			`UPDATE user_notification SET is_read = 1, read_ms = ? WHERE user_id = ? AND is_read = 0`,
			now, userID,
		)
		if err != nil {
			return 0, err
		}
		n, _ := res.RowsAffected()
		return int(n), nil
	}
	ph := make([]string, len(ids))
	args := []any{now, userID}
	for i, id := range ids {
		ph[i] = "?"
		args = append(args, id)
	}
	res, err := s.execWrite(ctx,
		`UPDATE user_notification SET is_read = 1, read_ms = ? WHERE user_id = ? AND is_read = 0 AND id IN (`+strings.Join(ph, ",")+`)`,
		args...,
	)
	if err != nil {
		return 0, err
	}
	n, _ := res.RowsAffected()
	return int(n), nil
}

// MarkUserNotificationsReadByRef marks unread notifications matching (userID, refKind, refID) as read.
func (s *Store) MarkUserNotificationsReadByRef(ctx context.Context, userID, refKind, refID string) (int, error) {
	if strings.TrimSpace(userID) == "" || strings.TrimSpace(refKind) == "" || strings.TrimSpace(refID) == "" {
		return 0, nil
	}
	now := time.Now().UnixMilli()
	res, err := s.execWrite(ctx,
		`UPDATE user_notification SET is_read = 1, read_ms = ? WHERE user_id = ? AND ref_kind = ? AND ref_id = ? AND is_read = 0`,
		now, userID, refKind, refID,
	)
	if err != nil {
		return 0, err
	}
	n, _ := res.RowsAffected()
	return int(n), nil
}
