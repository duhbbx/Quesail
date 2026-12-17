package db

import (
	"context"
	"database/sql"
	"errors"
	"time"
)

// ---------------- Export Jobs ----------------

const exportJobSelectCols = `id, asset_id, database_name, format, sql_text, file_path, row_count, mask_count, job_state, error_msg, created_by, created_ms, updated_ms`

func scanExportJob(scanner interface{ Scan(...any) error }) (ExportJob, error) {
	var j ExportJob
	var dbName, filePath, errMsg sql.NullString
	err := scanner.Scan(
		&j.ID, &j.AssetID, &dbName, &j.Format, &j.SQLText, &filePath,
		&j.RowCount, &j.MaskCount, &j.Status, &errMsg, &j.CreatedBy, &j.CreatedMs, &j.UpdatedMs,
	)
	if err != nil {
		return ExportJob{}, err
	}
	j.DatabaseName = dbName.String
	j.FilePath = filePath.String
	j.ErrorMsg = errMsg.String
	return j, nil
}

// CreateExportJob inserts a new export_job row.
func (s *Store) CreateExportJob(ctx context.Context, j ExportJob) (ExportJob, error) {
	now := time.Now().UnixMilli()
	if j.ID == "" {
		j.ID = NewUUIDv7()
	}
	if j.CreatedMs == 0 {
		j.CreatedMs = now
	}
	j.UpdatedMs = now
	if j.Status == "" {
		j.Status = "pending"
	}
	_, err := s.execWrite(ctx,
		`INSERT INTO export_job (id, asset_id, database_name, format, sql_text, file_path, row_count, mask_count, job_state, error_msg, created_by, created_ms, updated_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		j.ID, j.AssetID, nullStr(j.DatabaseName), j.Format, j.SQLText, nullStr(j.FilePath),
		j.RowCount, j.MaskCount, j.Status, nullStr(j.ErrorMsg), j.CreatedBy, j.CreatedMs, j.UpdatedMs,
	)
	return j, err
}

// UpdateExportJob updates mutable progress and result fields of an export_job.
func (s *Store) UpdateExportJob(ctx context.Context, j ExportJob) error {
	j.UpdatedMs = time.Now().UnixMilli()
	res, err := s.execWrite(ctx,
		`UPDATE export_job
		 SET file_path = ?, row_count = ?, mask_count = ?, job_state = ?, error_msg = ?, updated_ms = ?
		 WHERE id = ?`,
		nullStr(j.FilePath), j.RowCount, j.MaskCount, j.Status, nullStr(j.ErrorMsg), j.UpdatedMs, j.ID,
	)
	if err != nil {
		return err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return ErrNotFound
	}
	return nil
}

// GetExportJob fetches an export_job by ID.
func (s *Store) GetExportJob(ctx context.Context, id string) (ExportJob, error) {
	j, err := scanExportJob(s.queryRow(ctx, "SELECT "+exportJobSelectCols+" FROM export_job WHERE id = ?", id))
	if errors.Is(err, sql.ErrNoRows) {
		return ExportJob{}, ErrNotFound
	}
	return j, err
}

// ListExportJobs returns recent export jobs newest-first, optionally filtered by creator username.
func (s *Store) ListExportJobs(ctx context.Context, createdBy string, limit int) ([]ExportJob, error) {
	if limit <= 0 || limit > 200 {
		limit = 50
	}
	q := "SELECT " + exportJobSelectCols + " FROM export_job"
	var args []any
	if createdBy != "" {
		q += " WHERE created_by = ?"
		args = append(args, createdBy)
	}
	q += " ORDER BY created_ms DESC" + s.dialect.paginateSQL(limit, 0)
	rows, err := s.queryRows(ctx, q, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()

	out := make([]ExportJob, 0)
	for rows.Next() {
		j, err := scanExportJob(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, j)
	}
	return out, rows.Err()
}

// ---------------- Scheduled SQL Jobs ----------------

const scheduledSQLSelectCols = `id, job_name, asset_id, database_name, cron_expr, sql_text, channel_id, enabled, last_run_ms, last_status, last_summary, created_by, created_ms`

func scanScheduledSQLJob(scanner interface{ Scan(...any) error }) (ScheduledSQLJob, error) {
	var j ScheduledSQLJob
	var dbName, chID, lastStatus, lastSummary sql.NullString
	var enabled int
	err := scanner.Scan(
		&j.ID, &j.JobName, &j.AssetID, &dbName, &j.CronExpr, &j.SQLText,
		&chID, &enabled, &j.LastRunMs, &lastStatus, &lastSummary, &j.CreatedBy, &j.CreatedMs,
	)
	if err != nil {
		return ScheduledSQLJob{}, err
	}
	j.DatabaseName = dbName.String
	j.ChannelID = chID.String
	j.Enabled = enabled == 1
	j.LastStatus = lastStatus.String
	j.LastSummary = lastSummary.String
	return j, nil
}

// UpsertScheduledSQLJob inserts or updates a scheduled_sql_job.
func (s *Store) UpsertScheduledSQLJob(ctx context.Context, j ScheduledSQLJob) (ScheduledSQLJob, error) {
	now := time.Now().UnixMilli()
	if j.ID == "" {
		j.ID = NewUUIDv7()
	}
	if j.CreatedMs == 0 {
		j.CreatedMs = now
	}
	res, err := s.execWrite(ctx,
		`UPDATE scheduled_sql_job
		 SET job_name = ?, asset_id = ?, database_name = ?, cron_expr = ?, sql_text = ?, channel_id = ?, enabled = ?, last_run_ms = ?, last_status = ?, last_summary = ?
		 WHERE id = ?`,
		j.JobName, j.AssetID, nullStr(j.DatabaseName), j.CronExpr, j.SQLText,
		nullStr(j.ChannelID), boolToSmallInt(j.Enabled), j.LastRunMs, nullStr(j.LastStatus), nullStr(j.LastSummary), j.ID,
	)
	if err != nil {
		return ScheduledSQLJob{}, err
	}
	if n, _ := res.RowsAffected(); n > 0 {
		return j, nil
	}
	_, err = s.execWrite(ctx,
		`INSERT INTO scheduled_sql_job (id, job_name, asset_id, database_name, cron_expr, sql_text, channel_id, enabled, last_run_ms, last_status, last_summary, created_by, created_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		j.ID, j.JobName, j.AssetID, nullStr(j.DatabaseName), j.CronExpr, j.SQLText,
		nullStr(j.ChannelID), boolToSmallInt(j.Enabled), j.LastRunMs, nullStr(j.LastStatus), nullStr(j.LastSummary),
		j.CreatedBy, j.CreatedMs,
	)
	return j, err
}

// ListScheduledSQLJobs lists all scheduled SQL jobs ordered newest-first.
func (s *Store) ListScheduledSQLJobs(ctx context.Context) ([]ScheduledSQLJob, error) {
	rows, err := s.queryRows(ctx, "SELECT "+scheduledSQLSelectCols+" FROM scheduled_sql_job ORDER BY created_ms DESC")
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]ScheduledSQLJob, 0)
	for rows.Next() {
		j, err := scanScheduledSQLJob(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, j)
	}
	return out, rows.Err()
}

// GetScheduledSQLJob fetches a single scheduled_sql_job by ID.
func (s *Store) GetScheduledSQLJob(ctx context.Context, id string) (ScheduledSQLJob, error) {
	j, err := scanScheduledSQLJob(s.queryRow(ctx, "SELECT "+scheduledSQLSelectCols+" FROM scheduled_sql_job WHERE id = ?", id))
	if errors.Is(err, sql.ErrNoRows) {
		return ScheduledSQLJob{}, ErrNotFound
	}
	return j, err
}

// DeleteScheduledSQLJob deletes a scheduled_sql_job by ID.
func (s *Store) DeleteScheduledSQLJob(ctx context.Context, id string) error {
	res, err := s.execWrite(ctx, "DELETE FROM scheduled_sql_job WHERE id = ?", id)
	if err != nil {
		return err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return ErrNotFound
	}
	return nil
}

// ---------------- Notification Channels ----------------

const notifChannelSelectCols = `id, channel_name, channel_type, webhook_url, secret_token, enabled, created_ms`

func scanNotificationChannel(scanner interface{ Scan(...any) error }) (NotificationChannel, error) {
	var c NotificationChannel
	var token sql.NullString
	var enabled int
	err := scanner.Scan(&c.ID, &c.ChannelName, &c.ChannelType, &c.WebhookURL, &token, &enabled, &c.CreatedMs)
	if err != nil {
		return NotificationChannel{}, err
	}
	c.SecretToken = token.String
	c.Enabled = enabled == 1
	return c, nil
}

// UpsertNotificationChannel inserts or updates a notification_channel.
func (s *Store) UpsertNotificationChannel(ctx context.Context, c NotificationChannel) (NotificationChannel, error) {
	if c.ID == "" {
		c.ID = NewUUIDv7()
	}
	if c.CreatedMs == 0 {
		c.CreatedMs = time.Now().UnixMilli()
	}
	res, err := s.execWrite(ctx,
		`UPDATE notification_channel
		 SET channel_name = ?, channel_type = ?, webhook_url = ?, secret_token = ?, enabled = ?
		 WHERE id = ?`,
		c.ChannelName, c.ChannelType, c.WebhookURL, nullStr(c.SecretToken), boolToSmallInt(c.Enabled), c.ID,
	)
	if err != nil {
		return NotificationChannel{}, err
	}
	if n, _ := res.RowsAffected(); n > 0 {
		return c, nil
	}
	_, err = s.execWrite(ctx,
		`INSERT INTO notification_channel (id, channel_name, channel_type, webhook_url, secret_token, enabled, created_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?)`,
		c.ID, c.ChannelName, c.ChannelType, c.WebhookURL, nullStr(c.SecretToken), boolToSmallInt(c.Enabled), c.CreatedMs,
	)
	return c, err
}

// ListNotificationChannels returns all configured notification channels.
func (s *Store) ListNotificationChannels(ctx context.Context) ([]NotificationChannel, error) {
	rows, err := s.queryRows(ctx, "SELECT "+notifChannelSelectCols+" FROM notification_channel ORDER BY created_ms DESC")
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]NotificationChannel, 0)
	for rows.Next() {
		c, err := scanNotificationChannel(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, c)
	}
	return out, rows.Err()
}

// GetNotificationChannel fetches a notification channel by ID.
func (s *Store) GetNotificationChannel(ctx context.Context, id string) (NotificationChannel, error) {
	c, err := scanNotificationChannel(s.queryRow(ctx, "SELECT "+notifChannelSelectCols+" FROM notification_channel WHERE id = ?", id))
	if errors.Is(err, sql.ErrNoRows) {
		return NotificationChannel{}, ErrNotFound
	}
	return c, err
}

// DeleteNotificationChannel deletes a notification channel by ID.
func (s *Store) DeleteNotificationChannel(ctx context.Context, id string) error {
	res, err := s.execWrite(ctx, "DELETE FROM notification_channel WHERE id = ?", id)
	if err != nil {
		return err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return ErrNotFound
	}
	return nil
}

// ---------------- User MFA ----------------

// GetUserMFA retrieves a user's MFA record.
func (s *Store) GetUserMFA(ctx context.Context, userID string) (UserMFA, error) {
	var m UserMFA
	var enabled int
	err := s.queryRow(ctx,
		"SELECT user_id, secret_blob, enabled, updated_ms FROM user_mfa WHERE user_id = ?",
		userID,
	).Scan(&m.UserID, &m.SecretBlob, &enabled, &m.UpdatedMs)
	if errors.Is(err, sql.ErrNoRows) {
		return UserMFA{}, ErrNotFound
	}
	if err != nil {
		return UserMFA{}, err
	}
	m.Enabled = enabled == 1
	return m, nil
}

// UpsertUserMFA creates or updates a user's TOTP MFA record.
func (s *Store) UpsertUserMFA(ctx context.Context, m UserMFA) (UserMFA, error) {
	m.UpdatedMs = time.Now().UnixMilli()
	res, err := s.execWrite(ctx,
		`UPDATE user_mfa SET secret_blob = ?, enabled = ?, updated_ms = ? WHERE user_id = ?`,
		m.SecretBlob, boolToSmallInt(m.Enabled), m.UpdatedMs, m.UserID,
	)
	if err != nil {
		return UserMFA{}, err
	}
	if n, _ := res.RowsAffected(); n > 0 {
		return m, nil
	}
	_, err = s.execWrite(ctx,
		`INSERT INTO user_mfa (user_id, secret_blob, enabled, updated_ms) VALUES (?, ?, ?, ?)`,
		m.UserID, m.SecretBlob, boolToSmallInt(m.Enabled), m.UpdatedMs,
	)
	return m, err
}

// ---------------- Ticket Schedule ----------------

func scanTicketSchedule(scanner interface{ Scan(...any) error }) (TicketSchedule, error) {
	var ts TicketSchedule
	var winLabel, errMsg sql.NullString
	err := scanner.Scan(&ts.TicketID, &ts.ScheduledMs, &winLabel, &ts.Status, &errMsg, &ts.ScheduledBy, &ts.UpdatedMs)
	if err != nil {
		return TicketSchedule{}, err
	}
	ts.WindowLabel = winLabel.String
	ts.ErrorMsg = errMsg.String
	return ts, nil
}

// UpsertTicketSchedule inserts or updates a scheduled execution window for a ticket.
func (s *Store) UpsertTicketSchedule(ctx context.Context, ts TicketSchedule) (TicketSchedule, error) {
	ts.UpdatedMs = time.Now().UnixMilli()
	if ts.Status == "" {
		ts.Status = "scheduled"
	}
	res, err := s.execWrite(ctx,
		`UPDATE ticket_schedule
		 SET scheduled_ms = ?, window_label = ?, sched_state = ?, error_msg = ?, scheduled_by = ?, updated_ms = ?
		 WHERE ticket_id = ?`,
		ts.ScheduledMs, nullStr(ts.WindowLabel), ts.Status, nullStr(ts.ErrorMsg), ts.ScheduledBy, ts.UpdatedMs, ts.TicketID,
	)
	if err != nil {
		return TicketSchedule{}, err
	}
	if n, _ := res.RowsAffected(); n > 0 {
		return ts, nil
	}
	_, err = s.execWrite(ctx,
		`INSERT INTO ticket_schedule (ticket_id, scheduled_ms, window_label, sched_state, error_msg, scheduled_by, updated_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?)`,
		ts.TicketID, ts.ScheduledMs, nullStr(ts.WindowLabel), ts.Status, nullStr(ts.ErrorMsg), ts.ScheduledBy, ts.UpdatedMs,
	)
	return ts, err
}

// GetTicketSchedule retrieves a ticket schedule by ticket ID.
func (s *Store) GetTicketSchedule(ctx context.Context, ticketID string) (TicketSchedule, error) {
	ts, err := scanTicketSchedule(s.queryRow(ctx,
		"SELECT ticket_id, scheduled_ms, window_label, sched_state, error_msg, scheduled_by, updated_ms FROM ticket_schedule WHERE ticket_id = ?",
		ticketID,
	))
	if errors.Is(err, sql.ErrNoRows) {
		return TicketSchedule{}, ErrNotFound
	}
	return ts, err
}

// ListDueTicketSchedules returns scheduled ticket windows due at or before nowMs.
func (s *Store) ListDueTicketSchedules(ctx context.Context, nowMs int64) ([]TicketSchedule, error) {
	rows, err := s.queryRows(ctx,
		`SELECT ticket_id, scheduled_ms, window_label, sched_state, error_msg, scheduled_by, updated_ms
		 FROM ticket_schedule
		 WHERE sched_state = 'scheduled' AND scheduled_ms <= ?
		 ORDER BY scheduled_ms ASC`,
		nowMs,
	)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]TicketSchedule, 0)
	for rows.Next() {
		ts, err := scanTicketSchedule(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, ts)
	}
	return out, rows.Err()
}

// ---------------- Metrics Counts ----------------

// CountExportJobs returns total rows in export_job.
func (s *Store) CountExportJobs(ctx context.Context) (int64, error) {
	var cnt int64
	err := s.queryRow(ctx, "SELECT COUNT(*) FROM export_job").Scan(&cnt)
	return cnt, err
}

// CountMigrationJobs returns total rows in migration_job.
func (s *Store) CountMigrationJobs(ctx context.Context) (int64, error) {
	var cnt int64
	err := s.queryRow(ctx, "SELECT COUNT(*) FROM migration_job").Scan(&cnt)
	return cnt, err
}
