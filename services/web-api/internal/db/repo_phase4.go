package db

import (
	"context"
	"database/sql"
	"encoding/json"
	"strings"
	"time"
)

func scanDataAccessPolicies(rows *sql.Rows) ([]DataAccessPolicy, error) {
	defer rows.Close()
	out := make([]DataAccessPolicy, 0)
	for rows.Next() {
		var p DataAccessPolicy
		var assetID, dbName, schName, tblName, deniedRaw, rowFilter sql.NullString
		var enabledInt int
		if err := rows.Scan(
			&p.ID, &p.Name, &assetID, &dbName, &schName, &tblName,
			&p.SubjectType, &p.SubjectID, &deniedRaw, &rowFilter,
			&enabledInt, &p.CreatedBy, &p.CreatedMs, &p.UpdatedMs,
		); err != nil {
			return nil, err
		}
		p.AssetID = assetID.String
		p.DatabaseName = dbName.String
		p.SchemaName = schName.String
		p.TableName = tblName.String
		p.RowFilterExpr = rowFilter.String
		p.Enabled = enabledInt != 0
		if strings.TrimSpace(deniedRaw.String) != "" {
			_ = json.Unmarshal([]byte(deniedRaw.String), &p.DeniedColumns)
		}
		if p.DeniedColumns == nil {
			p.DeniedColumns = []string{}
		}
		out = append(out, p)
	}
	return out, rows.Err()
}

// UpsertDataAccessPolicy creates or updates a row/column-level access control policy.
func (s *Store) UpsertDataAccessPolicy(ctx context.Context, p DataAccessPolicy) (DataAccessPolicy, error) {
	now := time.Now().UnixMilli()
	if p.ID == "" {
		p.ID = NewUUIDv7()
	}
	if p.CreatedMs == 0 {
		p.CreatedMs = now
	}
	p.UpdatedMs = now
	if p.SubjectType == "" {
		p.SubjectType = "role"
	}
	if p.DeniedColumns == nil {
		p.DeniedColumns = []string{}
	}
	deniedJSON, _ := json.Marshal(p.DeniedColumns)

	_, err := s.execWrite(ctx, `INSERT INTO data_access_policy
		(id, name, asset_id, database_name, schema_name, table_name, subject_type, subject_id,
		 denied_columns_json, row_filter_expr, enabled, created_by, created_ms, updated_ms)
		VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
		ON CONFLICT(id) DO UPDATE SET
			name = excluded.name,
			asset_id = excluded.asset_id,
			database_name = excluded.database_name,
			schema_name = excluded.schema_name,
			table_name = excluded.table_name,
			subject_type = excluded.subject_type,
			subject_id = excluded.subject_id,
			denied_columns_json = excluded.denied_columns_json,
			row_filter_expr = excluded.row_filter_expr,
			enabled = excluded.enabled,
			updated_ms = excluded.updated_ms`,
		p.ID, p.Name, nullStr(p.AssetID), nullStr(p.DatabaseName), nullStr(p.SchemaName), nullStr(p.TableName),
		p.SubjectType, p.SubjectID, string(deniedJSON), nullStr(p.RowFilterExpr),
		boolToSmallInt(p.Enabled), p.CreatedBy, p.CreatedMs, p.UpdatedMs)
	return p, err
}

// ListDataAccessPolicies returns all configured RLS/CLS access policies ordered by updated_ms desc.
func (s *Store) ListDataAccessPolicies(ctx context.Context) ([]DataAccessPolicy, error) {
	rows, err := s.queryRows(ctx, `SELECT id, name, asset_id, database_name, schema_name, table_name,
		subject_type, subject_id, denied_columns_json, row_filter_expr, enabled, created_by, created_ms, updated_ms
		FROM data_access_policy ORDER BY updated_ms DESC`)
	if err != nil {
		return nil, err
	}
	return scanDataAccessPolicies(rows)
}

// ListMatchingDataAccessPolicies returns enabled policies matching optional asset/database/schema/table scope.
func (s *Store) ListMatchingDataAccessPolicies(ctx context.Context, assetID, database, schema, table string) ([]DataAccessPolicy, error) {
	rows, err := s.queryRows(ctx, `SELECT id, name, asset_id, database_name, schema_name, table_name,
		subject_type, subject_id, denied_columns_json, row_filter_expr, enabled, created_by, created_ms, updated_ms
		FROM data_access_policy
		WHERE enabled = 1 AND (asset_id IS NULL OR asset_id = '' OR asset_id = ?)
		ORDER BY created_ms ASC`, assetID)
	if err != nil {
		return nil, err
	}
	all, err := scanDataAccessPolicies(rows)
	if err != nil {
		return nil, err
	}
	out := make([]DataAccessPolicy, 0, len(all))
	for _, pol := range all {
		if pol.DatabaseName != "" && database != "" && !strings.EqualFold(pol.DatabaseName, database) {
			continue
		}
		if pol.SchemaName != "" && schema != "" && !strings.EqualFold(pol.SchemaName, schema) {
			continue
		}
		if pol.TableName != "" && table != "" && !strings.EqualFold(pol.TableName, table) {
			continue
		}
		out = append(out, pol)
	}
	return out, nil
}

// DeleteDataAccessPolicy removes a data access policy by ID.
func (s *Store) DeleteDataAccessPolicy(ctx context.Context, id string) error {
	_, err := s.execWrite(ctx, `DELETE FROM data_access_policy WHERE id = ?`, id)
	return err
}
