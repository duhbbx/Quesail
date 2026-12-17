package db

import (
	"context"
	"database/sql"
	"encoding/json"
	"time"
)

// ---------------- Ticket DML Snapshots ----------------

func (s *Store) CreateTicketDMLSnapshot(ctx context.Context, snap TicketDMLSnapshot) (TicketDMLSnapshot, error) {
	if snap.ID == "" {
		snap.ID = NewUUIDv7()
	}
	if snap.CreatedMs == 0 {
		snap.CreatedMs = time.Now().UnixMilli()
	}
	_, err := s.execWrite(ctx, `INSERT INTO ticket_dml_snapshot
		(id, ticket_id, asset_id, database_name, schema_name, table_name, operation, row_count, snapshot_blob, rollback_sql, created_ms)
		VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		snap.ID, snap.TicketID, snap.AssetID, nullStr(snap.DatabaseName), nullStr(snap.SchemaName),
		snap.TableName, snap.Operation, snap.RowCount, nullStr(snap.SnapshotBlob), snap.RollbackSQL, snap.CreatedMs)
	return snap, err
}

func (s *Store) ListTicketDMLSnapshots(ctx context.Context, ticketID string) ([]TicketDMLSnapshot, error) {
	rows, err := s.queryRows(ctx, `SELECT id, ticket_id, asset_id, database_name, schema_name, table_name,
		operation, row_count, snapshot_blob, rollback_sql, created_ms
		FROM ticket_dml_snapshot WHERE ticket_id = ? ORDER BY created_ms ASC`, ticketID)
	if err != nil {
		return nil, err
	}
	defer rows.Close()

	var out []TicketDMLSnapshot
	for rows.Next() {
		var snap TicketDMLSnapshot
		var dbName, schName, blob sql.NullString
		if err := rows.Scan(&snap.ID, &snap.TicketID, &snap.AssetID, &dbName, &schName, &snap.TableName,
			&snap.Operation, &snap.RowCount, &blob, &snap.RollbackSQL, &snap.CreatedMs); err != nil {
			return nil, err
		}
		snap.DatabaseName = dbName.String
		snap.SchemaName = schName.String
		snap.SnapshotBlob = blob.String
		out = append(out, snap)
	}
	return out, rows.Err()
}

func (s *Store) UpdateTicketRollbackSQL(ctx context.Context, ticketID, rollbackSQL string) error {
	now := time.Now().UnixMilli()
	_, err := s.execWrite(ctx, `UPDATE sql_ticket SET rollback_sql = ?, updated_ms = ? WHERE id = ?`, rollbackSQL, now, ticketID)
	return err
}

// ---------------- Release Pipelines ----------------

func (s *Store) UpsertReleasePipeline(ctx context.Context, rp ReleasePipeline) (ReleasePipeline, error) {
	now := time.Now().UnixMilli()
	if rp.ID == "" {
		rp.ID = NewUUIDv7()
	}
	if rp.CreatedMs == 0 {
		rp.CreatedMs = now
	}
	rp.UpdatedMs = now
	stagesJSON, _ := json.Marshal(rp.Stages)

	existing, err := s.GetReleasePipelineByID(ctx, rp.ID)
	if err == nil && existing.ID != "" {
		_, err = s.execWrite(ctx, `UPDATE release_pipeline SET title = ?, description = ?, ticket_kind = ?, sql_script = ?,
			stages_json = ?, cur_stage = ?, release_state = ?, updated_ms = ? WHERE id = ?`,
			rp.Title, nullStr(rp.Description), rp.TicketKind, rp.SQLScript, string(stagesJSON),
			rp.CurStage, rp.ReleaseState, rp.UpdatedMs, rp.ID)
		return rp, err
	}

	_, err = s.execWrite(ctx, `INSERT INTO release_pipeline
		(id, release_no, title, description, ticket_kind, sql_script, stages_json, cur_stage, release_state, created_by, created_ms, updated_ms)
		VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		rp.ID, rp.ReleaseNo, rp.Title, nullStr(rp.Description), rp.TicketKind, rp.SQLScript,
		string(stagesJSON), rp.CurStage, rp.ReleaseState, rp.CreatedBy, rp.CreatedMs, rp.UpdatedMs)
	return rp, err
}

func scanReleasePipeline(scanner interface{ Scan(...any) error }) (ReleasePipeline, error) {
	var rp ReleasePipeline
	var desc sql.NullString
	var stagesRaw string
	if err := scanner.Scan(&rp.ID, &rp.ReleaseNo, &rp.Title, &desc, &rp.TicketKind, &rp.SQLScript,
		&stagesRaw, &rp.CurStage, &rp.ReleaseState, &rp.CreatedBy, &rp.CreatedMs, &rp.UpdatedMs); err != nil {
		return ReleasePipeline{}, err
	}
	rp.Description = desc.String
	_ = json.Unmarshal([]byte(stagesRaw), &rp.Stages)
	if rp.Stages == nil {
		rp.Stages = []ReleaseStage{}
	}
	return rp, nil
}

func (s *Store) GetReleasePipelineByID(ctx context.Context, id string) (ReleasePipeline, error) {
	return scanReleasePipeline(s.queryRow(ctx, `SELECT id, release_no, title, description, ticket_kind, sql_script,
		stages_json, cur_stage, release_state, created_by, created_ms, updated_ms FROM release_pipeline WHERE id = ?`, id))
}

func (s *Store) ListReleasePipelines(ctx context.Context, limit int) ([]ReleasePipeline, error) {
	if limit <= 0 || limit > 200 {
		limit = 100
	}
	rows, err := s.queryRows(ctx, `SELECT id, release_no, title, description, ticket_kind, sql_script,
		stages_json, cur_stage, release_state, created_by, created_ms, updated_ms
		FROM release_pipeline ORDER BY created_ms DESC LIMIT ?`, limit)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	var out []ReleasePipeline
	for rows.Next() {
		rp, err := scanReleasePipeline(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, rp)
	}
	return out, rows.Err()
}

// ---------------- Schema Drift Checks ----------------

func (s *Store) UpsertSchemaDriftCheck(ctx context.Context, dc SchemaDriftCheck) (SchemaDriftCheck, error) {
	now := time.Now().UnixMilli()
	if dc.ID == "" {
		dc.ID = NewUUIDv7()
	}
	if dc.CreatedMs == 0 {
		dc.CreatedMs = now
	}
	if dc.LastState == "" {
		dc.LastState = "never"
	}
	dc.UpdatedMs = now
	diffJSON, _ := json.Marshal(dc.Diffs)

	existing, err := s.GetSchemaDriftCheckByID(ctx, dc.ID)
	if err == nil && existing.ID != "" {
		_, err = s.execWrite(ctx, `UPDATE schema_drift_check SET name = ?, baseline_asset_id = ?, baseline_db = ?, baseline_schema = ?,
			target_asset_id = ?, target_db = ?, target_schema = ?, cron_expr = ?, notify_channel_id = ?, is_enabled = ?,
			updated_ms = ? WHERE id = ?`,
			dc.Name, dc.BaselineAssetID, nullStr(dc.BaselineDB), nullStr(dc.BaselineSchema),
			dc.TargetAssetID, nullStr(dc.TargetDB), nullStr(dc.TargetSchema), nullStr(dc.CronExpr),
			nullStr(dc.NotifyChannelID), boolToSmallInt(dc.Enabled), dc.UpdatedMs, dc.ID)
		return dc, err
	}

	_, err = s.execWrite(ctx, `INSERT INTO schema_drift_check
		(id, name, baseline_asset_id, baseline_db, baseline_schema, target_asset_id, target_db, target_schema,
		 cron_expr, notify_channel_id, is_enabled, last_state, last_drift_count, last_diff_json, last_run_ms, created_by, created_ms, updated_ms)
		VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		dc.ID, dc.Name, dc.BaselineAssetID, nullStr(dc.BaselineDB), nullStr(dc.BaselineSchema),
		dc.TargetAssetID, nullStr(dc.TargetDB), nullStr(dc.TargetSchema), nullStr(dc.CronExpr),
		nullStr(dc.NotifyChannelID), boolToSmallInt(dc.Enabled), dc.LastState, dc.LastDriftCount,
		string(diffJSON), dc.LastRunMs, dc.CreatedBy, dc.CreatedMs, dc.UpdatedMs)
	return dc, err
}

func scanSchemaDriftCheck(scanner interface{ Scan(...any) error }) (SchemaDriftCheck, error) {
	var dc SchemaDriftCheck
	var bdb, bsch, tdb, tsch, cron, nchan, lstate, diffRaw sql.NullString
	var enabled int
	if err := scanner.Scan(&dc.ID, &dc.Name, &dc.BaselineAssetID, &bdb, &bsch,
		&dc.TargetAssetID, &tdb, &tsch, &cron, &nchan, &enabled, &lstate, &dc.LastDriftCount,
		&diffRaw, &dc.LastRunMs, &dc.CreatedBy, &dc.CreatedMs, &dc.UpdatedMs); err != nil {
		return SchemaDriftCheck{}, err
	}
	dc.BaselineDB = bdb.String
	dc.BaselineSchema = bsch.String
	dc.TargetDB = tdb.String
	dc.TargetSchema = tsch.String
	dc.CronExpr = cron.String
	dc.NotifyChannelID = nchan.String
	dc.Enabled = enabled == 1
	dc.LastState = lstate.String
	if dc.LastState == "" {
		dc.LastState = "never"
	}
	if diffRaw.String != "" {
		_ = json.Unmarshal([]byte(diffRaw.String), &dc.Diffs)
	}
	if dc.Diffs == nil {
		dc.Diffs = []SchemaDriftDiff{}
	}
	return dc, nil
}

func (s *Store) GetSchemaDriftCheckByID(ctx context.Context, id string) (SchemaDriftCheck, error) {
	return scanSchemaDriftCheck(s.queryRow(ctx, `SELECT id, name, baseline_asset_id, baseline_db, baseline_schema,
		target_asset_id, target_db, target_schema, cron_expr, notify_channel_id, is_enabled, last_state, last_drift_count,
		last_diff_json, last_run_ms, created_by, created_ms, updated_ms FROM schema_drift_check WHERE id = ?`, id))
}

func (s *Store) ListSchemaDriftChecks(ctx context.Context) ([]SchemaDriftCheck, error) {
	rows, err := s.queryRows(ctx, `SELECT id, name, baseline_asset_id, baseline_db, baseline_schema,
		target_asset_id, target_db, target_schema, cron_expr, notify_channel_id, is_enabled, last_state, last_drift_count,
		last_diff_json, last_run_ms, created_by, created_ms, updated_ms FROM schema_drift_check ORDER BY created_ms DESC`)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	var out []SchemaDriftCheck
	for rows.Next() {
		dc, err := scanSchemaDriftCheck(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, dc)
	}
	return out, rows.Err()
}

func (s *Store) UpdateSchemaDriftResult(ctx context.Context, id, state string, driftCount int, diffs []SchemaDriftDiff) error {
	now := time.Now().UnixMilli()
	diffJSON, _ := json.Marshal(diffs)
	_, err := s.execWrite(ctx, `UPDATE schema_drift_check SET last_state = ?, last_drift_count = ?, last_diff_json = ?, last_run_ms = ?, updated_ms = ? WHERE id = ?`,
		state, driftCount, string(diffJSON), now, now, id)
	return err
}

func (s *Store) DeleteSchemaDriftCheck(ctx context.Context, id string) error {
	_, err := s.execWrite(ctx, `DELETE FROM schema_drift_check WHERE id = ?`, id)
	return err
}

// ---------------- Data Archive Jobs ----------------

func (s *Store) UpsertDataArchiveJob(ctx context.Context, job DataArchiveJob) (DataArchiveJob, error) {
	now := time.Now().UnixMilli()
	if job.ID == "" {
		job.ID = NewUUIDv7()
	}
	if job.CreatedMs == 0 {
		job.CreatedMs = now
	}
	if job.RetainDays <= 0 {
		job.RetainDays = 90
	}
	if job.BatchSize <= 0 {
		job.BatchSize = 500
	}
	if job.SleepMs < 0 {
		job.SleepMs = 100
	}
	if job.LastState == "" {
		job.LastState = "never"
	}
	job.UpdatedMs = now

	existing, err := s.GetDataArchiveJobByID(ctx, job.ID)
	if err == nil && existing.ID != "" {
		_, err = s.execWrite(ctx, `UPDATE data_archive_job SET name = ?, asset_id = ?, database_name = ?, schema_name = ?,
			source_table = ?, target_table = ?, time_column = ?, retain_days = ?, extra_where = ?, batch_size = ?, sleep_ms = ?,
			delete_source = ?, cron_expr = ?, is_enabled = ?, updated_ms = ? WHERE id = ?`,
			job.Name, job.AssetID, nullStr(job.DatabaseName), nullStr(job.SchemaName),
			job.SourceTable, job.TargetTable, job.TimeColumn, job.RetainDays, nullStr(job.ExtraWhere),
			job.BatchSize, job.SleepMs, boolToSmallInt(job.DeleteSource), nullStr(job.CronExpr), boolToSmallInt(job.Enabled),
			job.UpdatedMs, job.ID)
		return job, err
	}

	_, err = s.execWrite(ctx, `INSERT INTO data_archive_job
		(id, name, asset_id, database_name, schema_name, source_table, target_table, time_column, retain_days, extra_where,
		 batch_size, sleep_ms, delete_source, cron_expr, is_enabled, last_state, last_archived_rows, last_deleted_rows, last_error, last_run_ms,
		 created_by, created_ms, updated_ms)
		VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		job.ID, job.Name, job.AssetID, nullStr(job.DatabaseName), nullStr(job.SchemaName),
		job.SourceTable, job.TargetTable, job.TimeColumn, job.RetainDays, nullStr(job.ExtraWhere),
		job.BatchSize, job.SleepMs, boolToSmallInt(job.DeleteSource), nullStr(job.CronExpr), boolToSmallInt(job.Enabled),
		job.LastState, job.LastArchivedRows, job.LastDeletedRows, nullStr(job.LastError), job.LastRunMs,
		job.CreatedBy, job.CreatedMs, job.UpdatedMs)
	return job, err
}

func scanDataArchiveJob(scanner interface{ Scan(...any) error }) (DataArchiveJob, error) {
	var job DataArchiveJob
	var dbName, schName, extraWhere, cron, lastState, lastErr sql.NullString
	var delSrc, enabled int
	if err := scanner.Scan(&job.ID, &job.Name, &job.AssetID, &dbName, &schName,
		&job.SourceTable, &job.TargetTable, &job.TimeColumn, &job.RetainDays, &extraWhere,
		&job.BatchSize, &job.SleepMs, &delSrc, &cron, &enabled, &lastState,
		&job.LastArchivedRows, &job.LastDeletedRows, &lastErr, &job.LastRunMs,
		&job.CreatedBy, &job.CreatedMs, &job.UpdatedMs); err != nil {
		return DataArchiveJob{}, err
	}
	job.DatabaseName = dbName.String
	job.SchemaName = schName.String
	job.ExtraWhere = extraWhere.String
	job.CronExpr = cron.String
	job.DeleteSource = delSrc == 1
	job.Enabled = enabled == 1
	job.LastState = lastState.String
	if job.LastState == "" {
		job.LastState = "never"
	}
	job.LastError = lastErr.String
	return job, nil
}

func (s *Store) GetDataArchiveJobByID(ctx context.Context, id string) (DataArchiveJob, error) {
	return scanDataArchiveJob(s.queryRow(ctx, `SELECT id, name, asset_id, database_name, schema_name,
		source_table, target_table, time_column, retain_days, extra_where, batch_size, sleep_ms, delete_source,
		cron_expr, is_enabled, last_state, last_archived_rows, last_deleted_rows, last_error, last_run_ms,
		created_by, created_ms, updated_ms FROM data_archive_job WHERE id = ?`, id))
}

func (s *Store) ListDataArchiveJobs(ctx context.Context) ([]DataArchiveJob, error) {
	rows, err := s.queryRows(ctx, `SELECT id, name, asset_id, database_name, schema_name,
		source_table, target_table, time_column, retain_days, extra_where, batch_size, sleep_ms, delete_source,
		cron_expr, is_enabled, last_state, last_archived_rows, last_deleted_rows, last_error, last_run_ms,
		created_by, created_ms, updated_ms FROM data_archive_job ORDER BY created_ms DESC`)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	var out []DataArchiveJob
	for rows.Next() {
		job, err := scanDataArchiveJob(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, job)
	}
	return out, rows.Err()
}

func (s *Store) UpdateDataArchiveResult(ctx context.Context, id, state string, archivedRows, deletedRows int64, errMsg string) error {
	now := time.Now().UnixMilli()
	_, err := s.execWrite(ctx, `UPDATE data_archive_job SET last_state = ?, last_archived_rows = ?, last_deleted_rows = ?, last_error = ?, last_run_ms = ?, updated_ms = ? WHERE id = ?`,
		state, archivedRows, deletedRows, nullStr(errMsg), now, now, id)
	return err
}

func (s *Store) DeleteDataArchiveJob(ctx context.Context, id string) error {
	_, err := s.execWrite(ctx, `DELETE FROM data_archive_job WHERE id = ?`, id)
	return err
}
