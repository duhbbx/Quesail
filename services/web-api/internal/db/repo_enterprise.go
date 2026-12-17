package db

import (
	"context"
	"database/sql"
	"encoding/json"
	"errors"
	"fmt"
	"strings"
	"time"
)

// ---------------- Sensitive Column Tags ----------------

// SensitiveColumnFilter configures ListSensitiveColumnTags queries.
type SensitiveColumnFilter struct {
	AssetID        string
	Category       string
	SensitivityLvl string
	EnabledOnly    bool
	Keyword        string
	Limit          int
	Offset         int
}

const sensitiveColSelect = `SELECT s.id, s.asset_id, COALESCE(a.asset_name, ''), s.db_name, s.schema_name, s.tbl_name, s.col_name,
	s.category, s.sensitivity_lvl, s.mask_algo, s.keep_prefix, s.keep_suffix, s.exempt_roles_json,
	s.detect_source, s.confidence, s.is_enabled, s.remark, s.updated_by, s.updated_ms
	FROM sensitive_column_tag s LEFT JOIN data_asset a ON a.id = s.asset_id`

func scanSensitiveColumnTag(scanner interface{ Scan(...any) error }) (SensitiveColumnTag, error) {
	var t SensitiveColumnTag
	var exemptRaw string
	var enabled int
	var remark sql.NullString
	if err := scanner.Scan(
		&t.ID, &t.AssetID, &t.AssetName, &t.DatabaseName, &t.SchemaName, &t.TableName, &t.ColumnName,
		&t.Category, &t.SensitivityLvl, &t.MaskAlgo, &t.KeepPrefix, &t.KeepSuffix, &exemptRaw,
		&t.DetectSource, &t.Confidence, &enabled, &remark, &t.UpdatedBy, &t.UpdatedMs,
	); err != nil {
		return SensitiveColumnTag{}, err
	}
	t.Enabled = enabled == 1
	t.Remark = remark.String
	_ = json.Unmarshal([]byte(exemptRaw), &t.ExemptRoles)
	if t.ExemptRoles == nil {
		t.ExemptRoles = []string{}
	}
	return t, nil
}

// UpsertSensitiveColumnTag inserts or updates a sensitive_column_tag keyed by (asset_id, db_name, schema_name, tbl_name, col_name).
// When forceOverwrite is false and an existing record was created manually, auto-scan updates preserve the manual policy.
func (s *Store) UpsertSensitiveColumnTag(ctx context.Context, tag SensitiveColumnTag, forceOverwrite bool) (SensitiveColumnTag, bool, error) {
	tag.AssetID = strings.TrimSpace(tag.AssetID)
	tag.DatabaseName = strings.TrimSpace(tag.DatabaseName)
	tag.SchemaName = strings.TrimSpace(tag.SchemaName)
	tag.TableName = strings.TrimSpace(tag.TableName)
	tag.ColumnName = strings.TrimSpace(tag.ColumnName)
	if tag.Category == "" {
		tag.Category = "custom"
	}
	if tag.SensitivityLvl == "" {
		tag.SensitivityLvl = "P3"
	}
	if tag.MaskAlgo == "" {
		tag.MaskAlgo = "keep_ends"
	}
	if tag.DetectSource == "" {
		tag.DetectSource = "manual"
	}
	if tag.ExemptRoles == nil {
		tag.ExemptRoles = []string{}
	}
	exemptRaw, _ := json.Marshal(tag.ExemptRoles)
	now := time.Now().UnixMilli()
	tag.UpdatedMs = now

	var existingID, existingSource string
	err := s.queryRow(ctx,
		`SELECT id, detect_source FROM sensitive_column_tag
		 WHERE asset_id = ? AND LOWER(db_name) = LOWER(?) AND LOWER(schema_name) = LOWER(?) AND LOWER(tbl_name) = LOWER(?) AND LOWER(col_name) = LOWER(?)`,
		tag.AssetID, tag.DatabaseName, tag.SchemaName, tag.TableName, tag.ColumnName,
	).Scan(&existingID, &existingSource)

	if err == nil && existingID != "" {
		if !forceOverwrite && existingSource == "manual" && tag.DetectSource != "manual" {
			loaded, gErr := s.GetSensitiveColumnTagByID(ctx, existingID)
			return loaded, false, gErr
		}
		tag.ID = existingID
		_, uErr := s.execWrite(ctx,
			`UPDATE sensitive_column_tag
			 SET category = ?, sensitivity_lvl = ?, mask_algo = ?, keep_prefix = ?, keep_suffix = ?,
			     exempt_roles_json = ?, detect_source = ?, confidence = ?, is_enabled = ?, remark = ?, updated_by = ?, updated_ms = ?
			 WHERE id = ?`,
			tag.Category, tag.SensitivityLvl, tag.MaskAlgo, tag.KeepPrefix, tag.KeepSuffix,
			string(exemptRaw), tag.DetectSource, tag.Confidence, boolToSmallInt(tag.Enabled), nullStr(tag.Remark), tag.UpdatedBy, tag.UpdatedMs, tag.ID,
		)
		if uErr != nil {
			return SensitiveColumnTag{}, false, uErr
		}
		loaded, gErr := s.GetSensitiveColumnTagByID(ctx, tag.ID)
		return loaded, false, gErr
	}
	if err != nil && !errors.Is(err, sql.ErrNoRows) {
		return SensitiveColumnTag{}, false, err
	}

	if tag.ID == "" {
		tag.ID = NewUUIDv7()
	}
	_, iErr := s.execWrite(ctx,
		`INSERT INTO sensitive_column_tag
		 (id, asset_id, db_name, schema_name, tbl_name, col_name, category, sensitivity_lvl, mask_algo, keep_prefix, keep_suffix,
		  exempt_roles_json, detect_source, confidence, is_enabled, remark, updated_by, updated_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		tag.ID, tag.AssetID, tag.DatabaseName, tag.SchemaName, tag.TableName, tag.ColumnName,
		tag.Category, tag.SensitivityLvl, tag.MaskAlgo, tag.KeepPrefix, tag.KeepSuffix,
		string(exemptRaw), tag.DetectSource, tag.Confidence, boolToSmallInt(tag.Enabled), nullStr(tag.Remark), tag.UpdatedBy, tag.UpdatedMs,
	)
	if iErr != nil {
		return SensitiveColumnTag{}, false, iErr
	}
	loaded, gErr := s.GetSensitiveColumnTagByID(ctx, tag.ID)
	return loaded, true, gErr
}

// UpdateSensitiveColumnTag updates mutable policy fields of a sensitive_column_tag by ID.
func (s *Store) UpdateSensitiveColumnTag(ctx context.Context, tag SensitiveColumnTag) (SensitiveColumnTag, error) {
	if tag.ExemptRoles == nil {
		tag.ExemptRoles = []string{}
	}
	exemptRaw, _ := json.Marshal(tag.ExemptRoles)
	tag.UpdatedMs = time.Now().UnixMilli()
	res, err := s.execWrite(ctx,
		`UPDATE sensitive_column_tag
		 SET category = ?, sensitivity_lvl = ?, mask_algo = ?, keep_prefix = ?, keep_suffix = ?,
		     exempt_roles_json = ?, detect_source = ?, is_enabled = ?, remark = ?, updated_by = ?, updated_ms = ?
		 WHERE id = ?`,
		tag.Category, tag.SensitivityLvl, tag.MaskAlgo, tag.KeepPrefix, tag.KeepSuffix,
		string(exemptRaw), firstNonEmptyStr(tag.DetectSource, "manual"), boolToSmallInt(tag.Enabled),
		nullStr(tag.Remark), tag.UpdatedBy, tag.UpdatedMs, tag.ID,
	)
	if err != nil {
		return SensitiveColumnTag{}, err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return SensitiveColumnTag{}, ErrNotFound
	}
	return s.GetSensitiveColumnTagByID(ctx, tag.ID)
}

// GetSensitiveColumnTagByID fetches one sensitive_column_tag by ID.
func (s *Store) GetSensitiveColumnTagByID(ctx context.Context, id string) (SensitiveColumnTag, error) {
	t, err := scanSensitiveColumnTag(s.queryRow(ctx, sensitiveColSelect+" WHERE s.id = ?", id))
	if errors.Is(err, sql.ErrNoRows) {
		return SensitiveColumnTag{}, ErrNotFound
	}
	return t, err
}

// DeleteSensitiveColumnTag deletes one sensitive_column_tag by ID.
func (s *Store) DeleteSensitiveColumnTag(ctx context.Context, id string) error {
	res, err := s.execWrite(ctx, "DELETE FROM sensitive_column_tag WHERE id = ?", id)
	if err != nil {
		return err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return ErrNotFound
	}
	return nil
}

// ListSensitiveColumnTags returns sensitive column tags matching filter criteria.
func (s *Store) ListSensitiveColumnTags(ctx context.Context, f SensitiveColumnFilter) ([]SensitiveColumnTag, error) {
	var conds []string
	var args []any
	if f.AssetID != "" {
		conds = append(conds, "s.asset_id = ?")
		args = append(args, f.AssetID)
	}
	if f.Category != "" {
		conds = append(conds, "s.category = ?")
		args = append(args, f.Category)
	}
	if f.SensitivityLvl != "" {
		conds = append(conds, "s.sensitivity_lvl = ?")
		args = append(args, f.SensitivityLvl)
	}
	if f.EnabledOnly {
		conds = append(conds, "s.is_enabled = 1")
	}
	if kw := strings.TrimSpace(strings.ToLower(f.Keyword)); kw != "" {
		like := "%" + kw + "%"
		conds = append(conds, "(LOWER(s.tbl_name) LIKE ? OR LOWER(s.col_name) LIKE ? OR LOWER(s.db_name) LIKE ? OR LOWER(COALESCE(s.remark, '')) LIKE ?)")
		args = append(args, like, like, like, like)
	}
	q := sensitiveColSelect
	if len(conds) > 0 {
		q += " WHERE " + strings.Join(conds, " AND ")
	}
	limit := f.Limit
	if limit <= 0 {
		limit = 200
	}
	q += " ORDER BY s.updated_ms DESC" + s.dialect.paginateSQL(limit, f.Offset)
	rows, err := s.queryRows(ctx, q, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]SensitiveColumnTag, 0)
	for rows.Next() {
		t, err := scanSensitiveColumnTag(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, t)
	}
	return out, rows.Err()
}

// ListEnabledSensitiveTagsByAsset loads all enabled sensitive column tags for a single asset.
func (s *Store) ListEnabledSensitiveTagsByAsset(ctx context.Context, assetID string) ([]SensitiveColumnTag, error) {
	return s.ListSensitiveColumnTags(ctx, SensitiveColumnFilter{
		AssetID:     assetID,
		EnabledOnly: true,
		Limit:       1000,
	})
}

// ---------------- Break-Glass Emergency Sessions ----------------

const breakGlassSelect = `SELECT b.id, b.session_no, b.user_id, b.username, b.asset_id,
	COALESCE(a.asset_name, ''), COALESCE(a.driver_key, ''), COALESCE(a.env_tier, ''),
	b.db_name, b.schema_name, b.access_scope, b.incident_ref, b.reason,
	b.session_state, b.review_state, b.reviewer_id, b.reviewer_name, b.review_note,
	b.mfa_verified, b.started_ms, b.expire_ms, b.ended_ms, b.reviewed_ms
	FROM break_glass_session b LEFT JOIN data_asset a ON a.id = b.asset_id`

func scanBreakGlassSession(scanner interface{ Scan(...any) error }) (BreakGlassSession, error) {
	var b BreakGlassSession
	var revID, revName, revNote sql.NullString
	var mfa int
	if err := scanner.Scan(
		&b.ID, &b.SessionNo, &b.UserID, &b.Username, &b.AssetID,
		&b.AssetName, &b.DriverKey, &b.EnvTier,
		&b.DatabaseName, &b.SchemaName, &b.AccessScope, &b.IncidentRef, &b.Reason,
		&b.SessionState, &b.ReviewState, &revID, &revName, &revNote,
		&mfa, &b.StartedMs, &b.ExpireMs, &b.EndedMs, &b.ReviewedMs,
	); err != nil {
		return BreakGlassSession{}, err
	}
	b.ReviewerID = revID.String
	b.ReviewerName = revName.String
	b.ReviewNote = revNote.String
	b.MFAVerified = mfa == 1
	return b, nil
}

// CreateBreakGlassSession inserts a new active emergency elevation session.
func (s *Store) CreateBreakGlassSession(ctx context.Context, b BreakGlassSession) (BreakGlassSession, error) {
	if b.ID == "" {
		b.ID = NewUUIDv7()
	}
	if b.SessionNo == "" {
		b.SessionNo = fmt.Sprintf("EMG-%s", strings.ToUpper(strings.ReplaceAll(NewUUIDv7(), "-", "")[:8]))
	}
	if b.StartedMs == 0 {
		b.StartedMs = time.Now().UnixMilli()
	}
	if b.SessionState == "" {
		b.SessionState = "active"
	}
	if b.ReviewState == "" {
		b.ReviewState = "pending"
	}
	_, err := s.execWrite(ctx,
		`INSERT INTO break_glass_session
		 (id, session_no, user_id, username, asset_id, db_name, schema_name, access_scope, incident_ref, reason,
		  session_state, review_state, reviewer_id, reviewer_name, review_note, mfa_verified, started_ms, expire_ms, ended_ms, reviewed_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		b.ID, b.SessionNo, b.UserID, b.Username, b.AssetID, b.DatabaseName, b.SchemaName, b.AccessScope, b.IncidentRef, b.Reason,
		b.SessionState, b.ReviewState, nullStr(b.ReviewerID), nullStr(b.ReviewerName), nullStr(b.ReviewNote),
		boolToSmallInt(b.MFAVerified), b.StartedMs, b.ExpireMs, b.EndedMs, b.ReviewedMs,
	)
	if err != nil {
		return BreakGlassSession{}, err
	}
	return s.GetBreakGlassSessionByID(ctx, b.ID)
}

// GetBreakGlassSessionByID retrieves a break_glass_session by ID.
func (s *Store) GetBreakGlassSessionByID(ctx context.Context, id string) (BreakGlassSession, error) {
	b, err := scanBreakGlassSession(s.queryRow(ctx, breakGlassSelect+" WHERE b.id = ?", id))
	if errors.Is(err, sql.ErrNoRows) {
		return BreakGlassSession{}, ErrNotFound
	}
	return b, err
}

// BreakGlassFilter configures ListBreakGlassSessions queries.
type BreakGlassFilter struct {
	UserID       string
	AssetID      string
	SessionState string
	ReviewState  string
	Limit        int
	Offset       int
}

// ListBreakGlassSessions lists emergency elevation sessions newest-first.
func (s *Store) ListBreakGlassSessions(ctx context.Context, f BreakGlassFilter) ([]BreakGlassSession, error) {
	var conds []string
	var args []any
	if f.UserID != "" {
		conds = append(conds, "b.user_id = ?")
		args = append(args, f.UserID)
	}
	if f.AssetID != "" {
		conds = append(conds, "b.asset_id = ?")
		args = append(args, f.AssetID)
	}
	if f.SessionState != "" {
		if f.SessionState == "ended" {
			conds = append(conds, "b.session_state IN ('revoked', 'expired')")
		} else {
			conds = append(conds, "b.session_state = ?")
			args = append(args, f.SessionState)
		}
	}
	if f.ReviewState != "" {
		conds = append(conds, "b.review_state = ?")
		args = append(args, f.ReviewState)
	}
	q := breakGlassSelect
	if len(conds) > 0 {
		q += " WHERE " + strings.Join(conds, " AND ")
	}
	limit := f.Limit
	if limit <= 0 {
		limit = 100
	}
	q += " ORDER BY b.started_ms DESC" + s.dialect.paginateSQL(limit, f.Offset)
	rows, err := s.queryRows(ctx, q, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]BreakGlassSession, 0)
	for rows.Next() {
		b, err := scanBreakGlassSession(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, b)
	}
	return out, rows.Err()
}

// ListActiveBreakGlassForUserAsset returns unexpired active sessions for a user (optionally scoped to one asset).
func (s *Store) ListActiveBreakGlassForUserAsset(ctx context.Context, userID, assetID string, nowMs int64) ([]BreakGlassSession, error) {
	conds := []string{"b.user_id = ?", "b.session_state = 'active'", "b.expire_ms > ?"}
	args := []any{userID, nowMs}
	if assetID != "" {
		conds = append(conds, "b.asset_id = ?")
		args = append(args, assetID)
	}
	q := breakGlassSelect + " WHERE " + strings.Join(conds, " AND ") + " ORDER BY b.expire_ms DESC"
	rows, err := s.queryRows(ctx, q, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]BreakGlassSession, 0)
	for rows.Next() {
		b, err := scanBreakGlassSession(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, b)
	}
	return out, rows.Err()
}

// ListExpiredActiveBreakGlass returns active sessions whose expire_ms <= nowMs.
func (s *Store) ListExpiredActiveBreakGlass(ctx context.Context, nowMs int64) ([]BreakGlassSession, error) {
	q := breakGlassSelect + " WHERE b.session_state = 'active' AND b.expire_ms <= ? ORDER BY b.expire_ms ASC"
	rows, err := s.queryRows(ctx, q, nowMs)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]BreakGlassSession, 0)
	for rows.Next() {
		b, err := scanBreakGlassSession(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, b)
	}
	return out, rows.Err()
}

// EndBreakGlassSession transitions an active session to revoked or expired.
func (s *Store) EndBreakGlassSession(ctx context.Context, id, newState string, endedMs int64) (BreakGlassSession, error) {
	res, err := s.execWrite(ctx,
		`UPDATE break_glass_session SET session_state = ?, ended_ms = ? WHERE id = ? AND session_state = 'active'`,
		newState, endedMs, id,
	)
	if err != nil {
		return BreakGlassSession{}, err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		if _, gErr := s.GetBreakGlassSessionByID(ctx, id); gErr != nil {
			return BreakGlassSession{}, gErr
		}
		return BreakGlassSession{}, ErrConflict
	}
	return s.GetBreakGlassSessionByID(ctx, id)
}

// ReviewBreakGlassSession records post-hoc audit sign-off for an emergency session.
func (s *Store) ReviewBreakGlassSession(ctx context.Context, id, reviewerID, reviewerName, note string, reviewedMs int64) (BreakGlassSession, error) {
	res, err := s.execWrite(ctx,
		`UPDATE break_glass_session
		 SET review_state = 'reviewed', reviewer_id = ?, reviewer_name = ?, review_note = ?, reviewed_ms = ?
		 WHERE id = ?`,
		reviewerID, reviewerName, nullStr(note), reviewedMs, id,
	)
	if err != nil {
		return BreakGlassSession{}, err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return BreakGlassSession{}, ErrNotFound
	}
	return s.GetBreakGlassSessionByID(ctx, id)
}

// ---------------- Notification Delivery Logs ----------------

// CreateNotificationDeliveryLog stores one webhook/IM notification delivery attempt.
func (s *Store) CreateNotificationDeliveryLog(ctx context.Context, d NotificationDeliveryLog) (NotificationDeliveryLog, error) {
	if d.ID == "" {
		d.ID = NewUUIDv7()
	}
	if d.CreatedMs == 0 {
		d.CreatedMs = time.Now().UnixMilli()
	}
	_, err := s.execWrite(ctx,
		`INSERT INTO notification_delivery_log
		 (id, channel_id, channel_name, channel_type, event_kind, ref_id, title, delivery_state, http_code, latency_ms, error_msg, payload_preview, created_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		d.ID, d.ChannelID, d.ChannelName, d.ChannelType, d.EventKind, nullStr(d.RefID),
		d.Title, d.DeliveryState, d.HTTPCode, d.LatencyMs, nullStr(d.ErrorMsg), nullStr(d.PayloadPreview), d.CreatedMs,
	)
	return d, err
}

// ListNotificationDeliveryLogs lists recent notification deliveries newest-first.
func (s *Store) ListNotificationDeliveryLogs(ctx context.Context, channelID string, limit, offset int) ([]NotificationDeliveryLog, error) {
	q := `SELECT id, channel_id, channel_name, channel_type, event_kind, ref_id, title, delivery_state, http_code, latency_ms, error_msg, payload_preview, created_ms
		  FROM notification_delivery_log`
	var args []any
	if channelID != "" {
		q += " WHERE channel_id = ?"
		args = append(args, channelID)
	}
	if limit <= 0 {
		limit = 100
	}
	q += " ORDER BY created_ms DESC" + s.dialect.paginateSQL(limit, offset)
	rows, err := s.queryRows(ctx, q, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]NotificationDeliveryLog, 0)
	for rows.Next() {
		var d NotificationDeliveryLog
		var refID, errMsg, preview sql.NullString
		if err := rows.Scan(
			&d.ID, &d.ChannelID, &d.ChannelName, &d.ChannelType, &d.EventKind, &refID,
			&d.Title, &d.DeliveryState, &d.HTTPCode, &d.LatencyMs, &errMsg, &preview, &d.CreatedMs,
		); err != nil {
			return nil, err
		}
		d.RefID = refID.String
		d.ErrorMsg = errMsg.String
		d.PayloadPreview = preview.String
		out = append(out, d)
	}
	return out, rows.Err()
}

// ---------------- Online DDL Jobs ----------------

const onlineDDLSelect = `SELECT j.id, j.ticket_id, j.asset_id, COALESCE(a.asset_name, ''), j.db_name, j.tbl_name, j.alter_sql, j.ddl_tool,
	j.job_state, j.progress_pct, j.copied_rows, j.total_rows, j.eta_sec, j.throttled, j.max_load, j.critical_load,
	j.chunk_size, j.cutover_mode, j.socket_path, j.cmd_preview, j.logs_json, j.error_msg, j.created_by, j.created_ms, j.updated_ms
	FROM online_ddl_job j LEFT JOIN data_asset a ON a.id = j.asset_id`

func scanOnlineDDLJob(scanner interface{ Scan(...any) error }) (OnlineDDLJob, error) {
	var j OnlineDDLJob
	var ticketID, maxLoad, critLoad, sockPath, cmdPrev, errMsg sql.NullString
	var logsRaw string
	var throttled int
	if err := scanner.Scan(
		&j.ID, &ticketID, &j.AssetID, &j.AssetName, &j.DatabaseName, &j.TableName, &j.AlterSQL, &j.DDLTool,
		&j.JobState, &j.ProgressPct, &j.CopiedRows, &j.TotalRows, &j.EtaSec, &throttled, &maxLoad, &critLoad,
		&j.ChunkSize, &j.CutoverMode, &sockPath, &cmdPrev, &logsRaw, &errMsg, &j.CreatedBy, &j.CreatedMs, &j.UpdatedMs,
	); err != nil {
		return OnlineDDLJob{}, err
	}
	j.TicketID = ticketID.String
	j.Throttled = throttled == 1
	j.MaxLoad = maxLoad.String
	j.CriticalLoad = critLoad.String
	j.SocketPath = sockPath.String
	j.CmdPreview = cmdPrev.String
	j.ErrorMsg = errMsg.String
	_ = json.Unmarshal([]byte(logsRaw), &j.Logs)
	if j.Logs == nil {
		j.Logs = []string{}
	}
	return j, nil
}

// UpsertOnlineDDLJob inserts or updates an online_ddl_job record.
func (s *Store) UpsertOnlineDDLJob(ctx context.Context, j OnlineDDLJob) (OnlineDDLJob, error) {
	now := time.Now().UnixMilli()
	if j.CreatedMs == 0 {
		j.CreatedMs = now
	}
	j.UpdatedMs = now
	if j.Logs == nil {
		j.Logs = []string{}
	}
	logsRaw, _ := json.Marshal(j.Logs)
	if j.ID == "" {
		j.ID = NewUUIDv7()
		_, err := s.execWrite(ctx,
			`INSERT INTO online_ddl_job
			 (id, ticket_id, asset_id, db_name, tbl_name, alter_sql, ddl_tool, job_state, progress_pct, copied_rows, total_rows,
			  eta_sec, throttled, max_load, critical_load, chunk_size, cutover_mode, socket_path, cmd_preview, logs_json, error_msg, created_by, created_ms, updated_ms)
			 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
			j.ID, nullStr(j.TicketID), j.AssetID, j.DatabaseName, j.TableName, j.AlterSQL, j.DDLTool,
			j.JobState, j.ProgressPct, j.CopiedRows, j.TotalRows, j.EtaSec, boolToSmallInt(j.Throttled),
			nullStr(j.MaxLoad), nullStr(j.CriticalLoad), j.ChunkSize, j.CutoverMode, nullStr(j.SocketPath),
			nullStr(j.CmdPreview), string(logsRaw), nullStr(j.ErrorMsg), j.CreatedBy, j.CreatedMs, j.UpdatedMs,
		)
		if err != nil {
			return OnlineDDLJob{}, err
		}
		return s.GetOnlineDDLJob(ctx, j.ID)
	}
	res, err := s.execWrite(ctx,
		`UPDATE online_ddl_job
		 SET job_state = ?, progress_pct = ?, copied_rows = ?, total_rows = ?, eta_sec = ?, throttled = ?,
		     max_load = ?, critical_load = ?, chunk_size = ?, socket_path = ?, logs_json = ?, error_msg = ?, updated_ms = ?
		 WHERE id = ?`,
		j.JobState, j.ProgressPct, j.CopiedRows, j.TotalRows, j.EtaSec, boolToSmallInt(j.Throttled),
		nullStr(j.MaxLoad), nullStr(j.CriticalLoad), j.ChunkSize, nullStr(j.SocketPath), string(logsRaw),
		nullStr(j.ErrorMsg), j.UpdatedMs, j.ID,
	)
	if err != nil {
		return OnlineDDLJob{}, err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		_, err = s.execWrite(ctx,
			`INSERT INTO online_ddl_job
			 (id, ticket_id, asset_id, db_name, tbl_name, alter_sql, ddl_tool, job_state, progress_pct, copied_rows, total_rows,
			  eta_sec, throttled, max_load, critical_load, chunk_size, cutover_mode, socket_path, cmd_preview, logs_json, error_msg, created_by, created_ms, updated_ms)
			 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
			j.ID, nullStr(j.TicketID), j.AssetID, j.DatabaseName, j.TableName, j.AlterSQL, j.DDLTool,
			j.JobState, j.ProgressPct, j.CopiedRows, j.TotalRows, j.EtaSec, boolToSmallInt(j.Throttled),
			nullStr(j.MaxLoad), nullStr(j.CriticalLoad), j.ChunkSize, j.CutoverMode, nullStr(j.SocketPath),
			nullStr(j.CmdPreview), string(logsRaw), nullStr(j.ErrorMsg), j.CreatedBy, j.CreatedMs, j.UpdatedMs,
		)
		if err != nil {
			return OnlineDDLJob{}, err
		}
	}
	return s.GetOnlineDDLJob(ctx, j.ID)
}

// GetOnlineDDLJob fetches one online_ddl_job by ID.
func (s *Store) GetOnlineDDLJob(ctx context.Context, id string) (OnlineDDLJob, error) {
	j, err := scanOnlineDDLJob(s.queryRow(ctx, onlineDDLSelect+" WHERE j.id = ?", id))
	if errors.Is(err, sql.ErrNoRows) {
		return OnlineDDLJob{}, ErrNotFound
	}
	return j, err
}

// ListOnlineDDLJobs lists online DDL jobs newest-first.
func (s *Store) ListOnlineDDLJobs(ctx context.Context, assetID string, limit, offset int) ([]OnlineDDLJob, error) {
	q := onlineDDLSelect
	var args []any
	if assetID != "" {
		q += " WHERE j.asset_id = ?"
		args = append(args, assetID)
	}
	if limit <= 0 {
		limit = 50
	}
	q += " ORDER BY j.created_ms DESC" + s.dialect.paginateSQL(limit, offset)
	rows, err := s.queryRows(ctx, q, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]OnlineDDLJob, 0)
	for rows.Next() {
		j, err := scanOnlineDDLJob(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, j)
	}
	return out, rows.Err()
}

// ---------------- Wire Proxy Ephemeral Tokens ----------------

const wireProxySelect = `SELECT t.id, t.token_prefix, t.token_hash, t.user_id, t.username, t.asset_id,
	COALESCE(a.asset_name, ''), COALESCE(a.driver_key, ''), COALESCE(a.env_tier, ''),
	t.db_name, t.access_mode, t.protocol_kind, t.token_state, t.expire_ms, t.conn_count, t.last_used_ms, t.created_ms
	FROM wire_proxy_token t LEFT JOIN data_asset a ON a.id = t.asset_id`

func scanWireProxyToken(scanner interface{ Scan(...any) error }) (WireProxyToken, error) {
	var w WireProxyToken
	if err := scanner.Scan(
		&w.ID, &w.TokenPrefix, &w.TokenHash, &w.UserID, &w.Username, &w.AssetID,
		&w.AssetName, &w.DriverKey, &w.EnvTier,
		&w.DatabaseName, &w.AccessMode, &w.ProtocolKind, &w.TokenState, &w.ExpireMs, &w.ConnCount, &w.LastUsedMs, &w.CreatedMs,
	); err != nil {
		return WireProxyToken{}, err
	}
	return w, nil
}

// CreateWireProxyToken persists a new hashed wire proxy access credential.
func (s *Store) CreateWireProxyToken(ctx context.Context, w WireProxyToken) (WireProxyToken, error) {
	if w.ID == "" {
		w.ID = NewUUIDv7()
	}
	if w.CreatedMs == 0 {
		w.CreatedMs = time.Now().UnixMilli()
	}
	if w.TokenState == "" {
		w.TokenState = "active"
	}
	_, err := s.execWrite(ctx,
		`INSERT INTO wire_proxy_token
		 (id, token_prefix, token_hash, user_id, username, asset_id, db_name, access_mode, protocol_kind, token_state, expire_ms, conn_count, last_used_ms, created_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		w.ID, w.TokenPrefix, w.TokenHash, w.UserID, w.Username, w.AssetID, w.DatabaseName, w.AccessMode, w.ProtocolKind, w.TokenState, w.ExpireMs, w.ConnCount, w.LastUsedMs, w.CreatedMs,
	)
	if err != nil {
		return WireProxyToken{}, err
	}
	return s.GetWireProxyTokenByID(ctx, w.ID)
}

// GetWireProxyTokenByID retrieves a wire_proxy_token by ID.
func (s *Store) GetWireProxyTokenByID(ctx context.Context, id string) (WireProxyToken, error) {
	w, err := scanWireProxyToken(s.queryRow(ctx, wireProxySelect+" WHERE t.id = ?", id))
	if errors.Is(err, sql.ErrNoRows) {
		return WireProxyToken{}, ErrNotFound
	}
	return w, err
}

// GetWireProxyTokenByHash retrieves a wire_proxy_token by SHA-256 hash.
func (s *Store) GetWireProxyTokenByHash(ctx context.Context, tokenHash string) (WireProxyToken, error) {
	w, err := scanWireProxyToken(s.queryRow(ctx, wireProxySelect+" WHERE t.token_hash = ?", tokenHash))
	if errors.Is(err, sql.ErrNoRows) {
		return WireProxyToken{}, ErrNotFound
	}
	return w, err
}

// ListWireProxyTokens lists wire proxy tokens newest-first.
func (s *Store) ListWireProxyTokens(ctx context.Context, userID, assetID, state string, limit, offset int) ([]WireProxyToken, error) {
	var conds []string
	var args []any
	if userID != "" {
		conds = append(conds, "t.user_id = ?")
		args = append(args, userID)
	}
	if assetID != "" {
		conds = append(conds, "t.asset_id = ?")
		args = append(args, assetID)
	}
	if state != "" {
		conds = append(conds, "t.token_state = ?")
		args = append(args, state)
	}
	q := wireProxySelect
	if len(conds) > 0 {
		q += " WHERE " + strings.Join(conds, " AND ")
	}
	if limit <= 0 {
		limit = 100
	}
	q += " ORDER BY t.created_ms DESC" + s.dialect.paginateSQL(limit, offset)
	rows, err := s.queryRows(ctx, q, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]WireProxyToken, 0)
	for rows.Next() {
		w, err := scanWireProxyToken(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, w)
	}
	return out, rows.Err()
}

// RevokeWireProxyToken revokes an active wire proxy token.
func (s *Store) RevokeWireProxyToken(ctx context.Context, id string) error {
	res, err := s.execWrite(ctx, "UPDATE wire_proxy_token SET token_state = 'revoked' WHERE id = ? AND token_state = 'active'", id)
	if err != nil {
		return err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		if _, gErr := s.GetWireProxyTokenByID(ctx, id); gErr != nil {
			return gErr
		}
		return nil
	}
	return nil
}

// TouchWireProxyToken increments connection count and updates last_used_ms.
func (s *Store) TouchWireProxyToken(ctx context.Context, id string, nowMs int64) error {
	_, err := s.execWrite(ctx, "UPDATE wire_proxy_token SET conn_count = conn_count + 1, last_used_ms = ? WHERE id = ?", nowMs, id)
	return err
}

// ExpireWireProxyTokens marks expired active wire proxy tokens as expired.
func (s *Store) ExpireWireProxyTokens(ctx context.Context, nowMs int64) (int64, error) {
	res, err := s.execWrite(ctx, "UPDATE wire_proxy_token SET token_state = 'expired' WHERE token_state = 'active' AND expire_ms > 0 AND expire_ms <= ?", nowMs)
	if err != nil {
		return 0, err
	}
	n, _ := res.RowsAffected()
	return n, nil
}

// ---------------- Intranet Edge Agents ----------------

const edgeAgentSelect = `SELECT id, agent_name, zone_id, token_hash, agent_state, agent_ver, host_name, remote_ip, active_tunnels, last_hb_ms, remark, created_ms, updated_ms FROM edge_agent`

func scanEdgeAgent(scanner interface{ Scan(...any) error }) (EdgeAgent, error) {
	var a EdgeAgent
	var ver, host, ip, remark sql.NullString
	if err := scanner.Scan(
		&a.ID, &a.AgentName, &a.ZoneID, &a.TokenHash, &a.AgentState,
		&ver, &host, &ip, &a.ActiveTunnels, &a.LastHBMs, &remark, &a.CreatedMs, &a.UpdatedMs,
	); err != nil {
		return EdgeAgent{}, err
	}
	a.AgentVer = ver.String
	a.HostName = host.String
	a.RemoteIP = ip.String
	a.Remark = remark.String
	return a, nil
}

// CreateEdgeAgent registers a new Edge Agent gateway node.
func (s *Store) CreateEdgeAgent(ctx context.Context, a EdgeAgent) (EdgeAgent, error) {
	if a.ID == "" {
		a.ID = NewUUIDv7()
	}
	now := time.Now().UnixMilli()
	if a.CreatedMs == 0 {
		a.CreatedMs = now
	}
	a.UpdatedMs = now
	if a.AgentState == "" {
		a.AgentState = "offline"
	}
	_, err := s.execWrite(ctx,
		`INSERT INTO edge_agent (id, agent_name, zone_id, token_hash, agent_state, agent_ver, host_name, remote_ip, active_tunnels, last_hb_ms, remark, created_ms, updated_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		a.ID, a.AgentName, a.ZoneID, a.TokenHash, a.AgentState, nullStr(a.AgentVer), nullStr(a.HostName), nullStr(a.RemoteIP),
		a.ActiveTunnels, a.LastHBMs, nullStr(a.Remark), a.CreatedMs, a.UpdatedMs,
	)
	if err != nil {
		return EdgeAgent{}, err
	}
	return s.GetEdgeAgentByID(ctx, a.ID)
}

// GetEdgeAgentByID retrieves an edge_agent by ID.
func (s *Store) GetEdgeAgentByID(ctx context.Context, id string) (EdgeAgent, error) {
	a, err := scanEdgeAgent(s.queryRow(ctx, edgeAgentSelect+" WHERE id = ?", id))
	if errors.Is(err, sql.ErrNoRows) {
		return EdgeAgent{}, ErrNotFound
	}
	return a, err
}

// GetEdgeAgentByTokenHash retrieves an edge_agent by SHA-256 token hash.
func (s *Store) GetEdgeAgentByTokenHash(ctx context.Context, tokenHash string) (EdgeAgent, error) {
	a, err := scanEdgeAgent(s.queryRow(ctx, edgeAgentSelect+" WHERE token_hash = ?", tokenHash))
	if errors.Is(err, sql.ErrNoRows) {
		return EdgeAgent{}, ErrNotFound
	}
	return a, err
}

// ListEdgeAgents lists registered Edge Agents optionally filtered by zoneID.
func (s *Store) ListEdgeAgents(ctx context.Context, zoneID string) ([]EdgeAgent, error) {
	q := edgeAgentSelect
	var args []any
	if zoneID != "" {
		q += " WHERE zone_id = ?"
		args = append(args, zoneID)
	}
	q += " ORDER BY created_ms DESC"
	rows, err := s.queryRows(ctx, q, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]EdgeAgent, 0)
	for rows.Next() {
		a, err := scanEdgeAgent(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, a)
	}
	return out, rows.Err()
}

// UpdateEdgeAgentHeartbeat updates runtime telemetry and marks an edge agent online.
func (s *Store) UpdateEdgeAgentHeartbeat(ctx context.Context, id, state, ver, hostName, remoteIP string, activeTunnels int, hbMs int64) error {
	_, err := s.execWrite(ctx,
		`UPDATE edge_agent
		 SET agent_state = ?, agent_ver = ?, host_name = ?, remote_ip = ?, active_tunnels = ?, last_hb_ms = ?, updated_ms = ?
		 WHERE id = ?`,
		state, nullStr(ver), nullStr(hostName), nullStr(remoteIP), activeTunnels, hbMs, hbMs, id,
	)
	return err
}

// UpdateEdgeAgentState updates an edge agent's operational state (online/offline/disabled).
func (s *Store) UpdateEdgeAgentState(ctx context.Context, id, state string) (EdgeAgent, error) {
	res, err := s.execWrite(ctx, "UPDATE edge_agent SET agent_state = ?, updated_ms = ? WHERE id = ?", state, time.Now().UnixMilli(), id)
	if err != nil {
		return EdgeAgent{}, err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return EdgeAgent{}, ErrNotFound
	}
	return s.GetEdgeAgentByID(ctx, id)
}

// UpdateEdgeAgentTokenHash rotates an edge agent's authentication token hash.
func (s *Store) UpdateEdgeAgentTokenHash(ctx context.Context, id, tokenHash string) (EdgeAgent, error) {
	res, err := s.execWrite(ctx, "UPDATE edge_agent SET token_hash = ?, updated_ms = ? WHERE id = ?", tokenHash, time.Now().UnixMilli(), id)
	if err != nil {
		return EdgeAgent{}, err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return EdgeAgent{}, ErrNotFound
	}
	return s.GetEdgeAgentByID(ctx, id)
}

// DeleteEdgeAgent removes an edge agent registration.
func (s *Store) DeleteEdgeAgent(ctx context.Context, id string) error {
	res, err := s.execWrite(ctx, "DELETE FROM edge_agent WHERE id = ?", id)
	if err != nil {
		return err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return ErrNotFound
	}
	return nil
}

func firstNonEmptyStr(vals ...string) string {
	for _, v := range vals {
		if strings.TrimSpace(v) != "" {
			return v
		}
	}
	return ""
}
