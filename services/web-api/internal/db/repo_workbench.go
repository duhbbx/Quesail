package db

import (
	"context"
	"database/sql"
	"encoding/json"
	"errors"
	"time"
)

// ListSavedQueries returns team-shared queries and private queries created by username.
func (s *Store) ListSavedQueries(ctx context.Context, username string) ([]SavedQuery, error) {
	rows, err := s.queryRows(ctx,
		`SELECT id, title, description, sql_text, tags_json, asset_id, database_name, visibility, created_by, updated_ms
		 FROM saved_query
		 WHERE visibility = 'team' OR created_by = ?
		 ORDER BY updated_ms DESC`,
		username,
	)
	if err != nil {
		return nil, err
	}
	defer rows.Close()

	out := make([]SavedQuery, 0)
	for rows.Next() {
		var q SavedQuery
		var desc, assetID, dbName sql.NullString
		var tagsRaw string
		if err := rows.Scan(&q.ID, &q.Title, &desc, &q.SQLText, &tagsRaw, &assetID, &dbName, &q.Visibility, &q.CreatedBy, &q.UpdatedMs); err != nil {
			return nil, err
		}
		q.Description = desc.String
		q.AssetID = assetID.String
		q.DatabaseName = dbName.String
		q.Tags = make([]string, 0)
		_ = json.Unmarshal([]byte(tagsRaw), &q.Tags)
		out = append(out, q)
	}
	return out, rows.Err()
}

// UpsertSavedQuery creates or updates a saved SQL query in metadata storage.
func (s *Store) UpsertSavedQuery(ctx context.Context, q SavedQuery) (SavedQuery, error) {
	if q.ID == "" {
		q.ID = NewUUIDv7()
	}
	if q.Visibility != "private" {
		q.Visibility = "team"
	}
	if q.Tags == nil {
		q.Tags = make([]string, 0)
	}
	q.UpdatedMs = time.Now().UnixMilli()
	tagsBytes, _ := json.Marshal(q.Tags)

	res, err := s.execWrite(ctx,
		`UPDATE saved_query
		 SET title = ?, description = ?, sql_text = ?, tags_json = ?, asset_id = ?, database_name = ?, visibility = ?, updated_ms = ?
		 WHERE id = ?`,
		q.Title, nullStr(q.Description), q.SQLText, string(tagsBytes), nullStr(q.AssetID), nullStr(q.DatabaseName), q.Visibility, q.UpdatedMs, q.ID,
	)
	if err != nil {
		return SavedQuery{}, err
	}
	if n, _ := res.RowsAffected(); n > 0 {
		return q, nil
	}
	_, err = s.execWrite(ctx,
		`INSERT INTO saved_query (id, title, description, sql_text, tags_json, asset_id, database_name, visibility, created_by, updated_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		q.ID, q.Title, nullStr(q.Description), q.SQLText, string(tagsBytes), nullStr(q.AssetID), nullStr(q.DatabaseName), q.Visibility, q.CreatedBy, q.UpdatedMs,
	)
	return q, err
}

// DeleteSavedQuery deletes a saved query when owned by username or actor is superadmin.
func (s *Store) DeleteSavedQuery(ctx context.Context, id, username string, isSuperAdmin bool) error {
	var owner string
	err := s.queryRow(ctx, "SELECT created_by FROM saved_query WHERE id = ?", id).Scan(&owner)
	if errors.Is(err, sql.ErrNoRows) {
		return ErrNotFound
	}
	if err != nil {
		return err
	}
	if !isSuperAdmin && owner != username {
		return ErrConflict
	}
	_, err = s.execWrite(ctx, "DELETE FROM saved_query WHERE id = ?", id)
	return err
}

// UpsertMigrationJob inserts or updates a persisted background migration job.
func (s *Store) UpsertMigrationJob(ctx context.Context, j MigrationJob) (MigrationJob, error) {
	now := time.Now().UnixMilli()
	if j.ID == "" {
		j.ID = NewUUIDv7()
	}
	if j.CreatedMs == 0 {
		j.CreatedMs = now
	}
	j.UpdatedMs = now
	if j.Tables == nil {
		j.Tables = make([]string, 0)
	}
	if j.Logs == nil {
		j.Logs = make([]string, 0)
	}

	tablesBytes, _ := json.Marshal(j.Tables)
	optsBytes, _ := json.Marshal(j.Options)
	logsBytes, _ := json.Marshal(j.Logs)

	res, err := s.execWrite(ctx,
		`UPDATE migration_job
		 SET job_name = ?, job_state = ?, total_tables = ?, done_tables = ?, total_rows = ?, migrated_rows = ?, progress_pct = ?, logs_json = ?, generated_sql = ?, error_msg = ?, updated_ms = ?
		 WHERE id = ?`,
		j.JobName, j.JobState, j.TotalTables, j.DoneTables, j.TotalRows, j.MigratedRows, j.ProgressPct, string(logsBytes), nullStr(j.GeneratedSQL), nullStr(j.ErrorMsg), j.UpdatedMs, j.ID,
	)
	if err != nil {
		return MigrationJob{}, err
	}
	if n, _ := res.RowsAffected(); n > 0 {
		return j, nil
	}
	_, err = s.execWrite(ctx,
		`INSERT INTO migration_job (id, job_name, source_asset_id, target_asset_id, source_db, target_db, tables_json, options_json, job_state, total_tables, done_tables, total_rows, migrated_rows, progress_pct, logs_json, generated_sql, error_msg, created_by, created_ms, updated_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		j.ID, j.JobName, j.SourceAssetID, j.TargetAssetID, nullStr(j.SourceDB), nullStr(j.TargetDB),
		string(tablesBytes), string(optsBytes), j.JobState, j.TotalTables, j.DoneTables, j.TotalRows, j.MigratedRows, j.ProgressPct,
		string(logsBytes), nullStr(j.GeneratedSQL), nullStr(j.ErrorMsg), j.CreatedBy, j.CreatedMs, j.UpdatedMs,
	)
	return j, err
}

func scanMigrationJob(scanner interface{ Scan(dest ...any) error }) (MigrationJob, error) {
	var j MigrationJob
	var srcDB, tgtDB, genSQL, errMsg sql.NullString
	var tablesRaw, optsRaw, logsRaw string
	err := scanner.Scan(
		&j.ID, &j.JobName, &j.SourceAssetID, &j.TargetAssetID, &srcDB, &tgtDB,
		&tablesRaw, &optsRaw, &j.JobState, &j.TotalTables, &j.DoneTables, &j.TotalRows, &j.MigratedRows, &j.ProgressPct,
		&logsRaw, &genSQL, &errMsg, &j.CreatedBy, &j.CreatedMs, &j.UpdatedMs,
	)
	if err != nil {
		return MigrationJob{}, err
	}
	j.SourceDB = srcDB.String
	j.TargetDB = tgtDB.String
	j.GeneratedSQL = genSQL.String
	j.ErrorMsg = errMsg.String
	j.Tables = make([]string, 0)
	j.Logs = make([]string, 0)
	_ = json.Unmarshal([]byte(tablesRaw), &j.Tables)
	_ = json.Unmarshal([]byte(optsRaw), &j.Options)
	_ = json.Unmarshal([]byte(logsRaw), &j.Logs)
	return j, nil
}

// GetMigrationJob retrieves a single migration job by ID.
func (s *Store) GetMigrationJob(ctx context.Context, id string) (MigrationJob, error) {
	row := s.queryRow(ctx,
		`SELECT id, job_name, source_asset_id, target_asset_id, source_db, target_db, tables_json, options_json, job_state, total_tables, done_tables, total_rows, migrated_rows, progress_pct, logs_json, generated_sql, error_msg, created_by, created_ms, updated_ms
		 FROM migration_job WHERE id = ?`,
		id,
	)
	j, err := scanMigrationJob(row)
	if errors.Is(err, sql.ErrNoRows) {
		return MigrationJob{}, ErrNotFound
	}
	return j, err
}

// ListMigrationJobs lists recent migration jobs newest-first.
func (s *Store) ListMigrationJobs(ctx context.Context, limit int) ([]MigrationJob, error) {
	if limit <= 0 || limit > 100 {
		limit = 30
	}
	rows, err := s.queryRows(ctx,
		`SELECT id, job_name, source_asset_id, target_asset_id, source_db, target_db, tables_json, options_json, job_state, total_tables, done_tables, total_rows, migrated_rows, progress_pct, logs_json, generated_sql, error_msg, created_by, created_ms, updated_ms
		 FROM migration_job ORDER BY created_ms DESC`+s.dialect.paginateSQL(limit, 0),
	)
	if err != nil {
		return nil, err
	}
	defer rows.Close()

	out := make([]MigrationJob, 0)
	for rows.Next() {
		j, err := scanMigrationJob(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, j)
	}
	return out, rows.Err()
}
