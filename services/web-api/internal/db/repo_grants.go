package db

import (
	"context"
	"crypto/rand"
	"database/sql"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"strings"
	"time"
)

func normalizeGrantScopeName(raw string) string {
	s := strings.TrimSpace(raw)
	if s == "" {
		return "*"
	}
	return s
}

func normalizeAccessMode(raw string) string {
	switch strings.ToLower(strings.TrimSpace(raw)) {
	case "ddl":
		return "ddl"
	case "write":
		return "write"
	default:
		return "read"
	}
}

// CreateUserAssetGrant inserts or updates a fine-grained (user, asset, database, schema) grant.
func (s *Store) CreateUserAssetGrant(ctx context.Context, g UserAssetGrant) (UserAssetGrant, error) {
	now := time.Now().UnixMilli()
	g.DatabaseName = normalizeGrantScopeName(g.DatabaseName)
	g.SchemaName = normalizeGrantScopeName(g.SchemaName)
	g.AccessMode = normalizeAccessMode(g.AccessMode)
	if g.CreatedMs == 0 {
		g.CreatedMs = now
	}
	g.UpdatedMs = now

	var saved UserAssetGrant
	err := s.withWriteTx(ctx, func(tx *sql.Tx) error {
		var existingID string
		err := tx.QueryRowContext(
			ctx,
			s.dialect.Rebind(`SELECT id FROM user_asset_grant WHERE user_id = ? AND asset_id = ? AND LOWER(database_name) = LOWER(?) AND LOWER(schema_name) = LOWER(?)`),
			g.UserID, g.AssetID, g.DatabaseName, g.SchemaName,
		).Scan(&existingID)
		if err == nil && existingID != "" {
			if _, err := tx.ExecContext(
				ctx,
				s.dialect.Rebind(`UPDATE user_asset_grant SET database_name = ?, schema_name = ?, access_mode = ?, expire_ms = ?, granted_by = ?, remark = ?, updated_ms = ? WHERE id = ?`),
				g.DatabaseName, g.SchemaName, g.AccessMode, g.ExpireMs, g.GrantedBy, nullStr(g.Remark), now, existingID,
			); err != nil {
				return err
			}
			g.ID = existingID
			saved = g
			return nil
		}
		if err != nil && !errors.Is(err, sql.ErrNoRows) {
			return err
		}
		if g.ID == "" {
			g.ID = NewUUIDv7()
		}
		if _, err := tx.ExecContext(
			ctx,
			s.dialect.Rebind(`INSERT INTO user_asset_grant (id, user_id, asset_id, database_name, schema_name, access_mode, expire_ms, granted_by, remark, created_ms, updated_ms) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`),
			g.ID, g.UserID, g.AssetID, g.DatabaseName, g.SchemaName, g.AccessMode, g.ExpireMs, g.GrantedBy, nullStr(g.Remark), g.CreatedMs, g.UpdatedMs,
		); err != nil {
			return err
		}
		saved = g
		return nil
	})
	return saved, err
}

// ListUserAssetGrants lists grants for a user (and optionally an asset), hydrating asset summary fields.
func (s *Store) ListUserAssetGrants(ctx context.Context, userID, assetID string, activeOnly bool, nowMs int64) ([]UserAssetGrant, error) {
	var conds []string
	var args []any
	if strings.TrimSpace(userID) != "" {
		conds = append(conds, "g.user_id = ?")
		args = append(args, userID)
	}
	if strings.TrimSpace(assetID) != "" {
		conds = append(conds, "g.asset_id = ?")
		args = append(args, assetID)
	}
	if activeOnly {
		if nowMs <= 0 {
			nowMs = time.Now().UnixMilli()
		}
		conds = append(conds, "(g.expire_ms = 0 OR g.expire_ms > ?)")
		args = append(args, nowMs)
	}
	q := `SELECT g.id, g.user_id, g.asset_id, COALESCE(a.asset_name, ''), COALESCE(a.driver_key, ''), COALESCE(a.env_tier, ''),
	             g.database_name, g.schema_name, g.access_mode, g.expire_ms, g.granted_by, COALESCE(g.remark, ''), g.created_ms, g.updated_ms
	      FROM user_asset_grant g
	      LEFT JOIN data_asset a ON a.id = g.asset_id`
	if len(conds) > 0 {
		q += " WHERE " + strings.Join(conds, " AND ")
	}
	q += " ORDER BY g.updated_ms DESC, g.created_ms DESC"

	rows, err := s.queryRows(ctx, q, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()

	out := make([]UserAssetGrant, 0)
	for rows.Next() {
		var item UserAssetGrant
		if err := rows.Scan(
			&item.ID, &item.UserID, &item.AssetID, &item.AssetName, &item.DriverKey, &item.EnvTier,
			&item.DatabaseName, &item.SchemaName, &item.AccessMode, &item.ExpireMs, &item.GrantedBy,
			&item.Remark, &item.CreatedMs, &item.UpdatedMs,
		); err != nil {
			return nil, err
		}
		out = append(out, item)
	}
	return out, rows.Err()
}

// DeleteUserAssetGrant removes a grant by ID.
func (s *Store) DeleteUserAssetGrant(ctx context.Context, grantID string) error {
	res, err := s.execWrite(ctx, "DELETE FROM user_asset_grant WHERE id = ?", grantID)
	if err != nil {
		return err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return ErrNotFound
	}
	return nil
}

func generateRequestNo() string {
	var b [3]byte
	_, _ = rand.Read(b[:])
	return fmt.Sprintf("DAR-%s-%s", time.Now().Format("20060102"), strings.ToUpper(hex.EncodeToString(b[:])))
}

// CreateDBAccessRequest creates a new free-text database/schema access request.
func (s *Store) CreateDBAccessRequest(ctx context.Context, req DBAccessRequest) (DBAccessRequest, error) {
	now := time.Now().UnixMilli()
	if req.ID == "" {
		req.ID = NewUUIDv7()
	}
	if req.RequestNo == "" {
		req.RequestNo = generateRequestNo()
	}
	req.AccessMode = normalizeAccessMode(req.AccessMode)
	if req.ExpireHours < 0 {
		req.ExpireHours = 0
	}
	if req.ReqState == "" {
		req.ReqState = "pending"
	}
	req.CreatedMs = now
	req.UpdatedMs = now

	grantedStr := ""
	if len(req.GrantedJSON) > 0 {
		grantedStr = string(req.GrantedJSON)
	}

	_, err := s.execWrite(ctx,
		`INSERT INTO db_access_request (id, request_no, applicant_id, applicant_name, requested_scope, access_mode, expire_hours, reason, req_state, reviewer_id, reviewer_name, review_remark, granted_json, created_ms, updated_ms, decided_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		req.ID, req.RequestNo, req.ApplicantID, req.ApplicantName, req.RequestedScope, req.AccessMode, req.ExpireHours,
		req.Reason, req.ReqState, nullStr(req.ReviewerID), nullStr(req.ReviewerName), nullStr(req.ReviewRemark),
		nullStr(grantedStr), req.CreatedMs, req.UpdatedMs, req.DecidedMs,
	)
	if err != nil {
		return DBAccessRequest{}, err
	}
	return req, nil
}

const accessRequestSelectSQL = `SELECT r.id, r.request_no, r.applicant_id, r.applicant_name, COALESCE(u.email, ''),
	r.requested_scope, r.access_mode, r.expire_hours, r.reason, r.req_state,
	COALESCE(r.reviewer_id, ''), COALESCE(r.reviewer_name, ''), COALESCE(r.review_remark, ''),
	COALESCE(r.granted_json, ''), r.created_ms, r.updated_ms, r.decided_ms
	FROM db_access_request r
	LEFT JOIN sys_user u ON u.id = r.applicant_id`

func scanDBAccessRequest(row interface{ Scan(...any) error }) (DBAccessRequest, error) {
	var item DBAccessRequest
	var grantedRaw string
	if err := row.Scan(
		&item.ID, &item.RequestNo, &item.ApplicantID, &item.ApplicantName, &item.ApplicantEmail,
		&item.RequestedScope, &item.AccessMode, &item.ExpireHours, &item.Reason, &item.ReqState,
		&item.ReviewerID, &item.ReviewerName, &item.ReviewRemark, &grantedRaw,
		&item.CreatedMs, &item.UpdatedMs, &item.DecidedMs,
	); err != nil {
		return DBAccessRequest{}, err
	}
	if strings.TrimSpace(grantedRaw) != "" {
		item.GrantedJSON = json.RawMessage(grantedRaw)
	}
	return item, nil
}

// GetDBAccessRequestByID fetches one DB access request by primary key.
func (s *Store) GetDBAccessRequestByID(ctx context.Context, id string) (DBAccessRequest, error) {
	item, err := scanDBAccessRequest(s.queryRow(ctx, accessRequestSelectSQL+" WHERE r.id = ?", id))
	if errors.Is(err, sql.ErrNoRows) {
		return DBAccessRequest{}, ErrNotFound
	}
	return item, err
}

// ListDBAccessRequests lists access requests with optional applicant and state filters.
func (s *Store) ListDBAccessRequests(ctx context.Context, applicantID, state string, limit, offset int) ([]DBAccessRequest, error) {
	var conds []string
	var args []any
	if strings.TrimSpace(applicantID) != "" {
		conds = append(conds, "r.applicant_id = ?")
		args = append(args, applicantID)
	}
	if strings.TrimSpace(state) != "" {
		conds = append(conds, "r.req_state = ?")
		args = append(args, state)
	}
	q := accessRequestSelectSQL
	if len(conds) > 0 {
		q += " WHERE " + strings.Join(conds, " AND ")
	}
	q += " ORDER BY r.created_ms DESC" + s.dialect.paginateSQL(limit, offset)

	rows, err := s.queryRows(ctx, q, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]DBAccessRequest, 0)
	for rows.Next() {
		item, err := scanDBAccessRequest(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, item)
	}
	return out, rows.Err()
}

// CountPendingDBAccessRequests returns the number of pending DB access requests.
func (s *Store) CountPendingDBAccessRequests(ctx context.Context) (int, error) {
	var cnt int
	err := s.queryRow(ctx, "SELECT COUNT(*) FROM db_access_request WHERE req_state = ?", "pending").Scan(&cnt)
	return cnt, err
}

// UpdateDBAccessRequestDecision atomically updates a pending request to approved/rejected/cancelled.
func (s *Store) UpdateDBAccessRequestDecision(ctx context.Context, id, state, reviewerID, reviewerName, remark string, grantedJSON json.RawMessage) (DBAccessRequest, error) {
	now := time.Now().UnixMilli()
	grantedStr := ""
	if len(grantedJSON) > 0 {
		grantedStr = string(grantedJSON)
	}
	var updated DBAccessRequest
	err := s.withWriteTx(ctx, func(tx *sql.Tx) error {
		var curState string
		if err := tx.QueryRowContext(ctx, s.dialect.Rebind("SELECT req_state FROM db_access_request WHERE id = ?"), id).Scan(&curState); err != nil {
			if errors.Is(err, sql.ErrNoRows) {
				return ErrNotFound
			}
			return err
		}
		if curState != "pending" {
			return ErrConflict
		}
		if _, err := tx.ExecContext(ctx, s.dialect.Rebind(
			`UPDATE db_access_request SET req_state = ?, reviewer_id = ?, reviewer_name = ?, review_remark = ?, granted_json = ?, updated_ms = ?, decided_ms = ? WHERE id = ?`,
		), state, nullStr(reviewerID), nullStr(reviewerName), nullStr(remark), nullStr(grantedStr), now, now, id); err != nil {
			return err
		}
		return nil
	})
	if err != nil {
		return DBAccessRequest{}, err
	}
	updated, err = s.GetDBAccessRequestByID(ctx, id)
	return updated, err
}
