package db

import (
	"context"
	"database/sql"
	"encoding/json"
	"errors"
	"time"
)

// ListGitOpsRepos returns configured GitOps repository bindings.
func (s *Store) ListGitOpsRepos(ctx context.Context) ([]GitOpsRepo, error) {
	rows, err := s.queryRows(ctx,
		`SELECT id, repo_name, provider, repo_url, target_branch, sql_path_glob, asset_id, database_name, schema_name,
		        webhook_secret, comment_api_token, auto_create_ticket, enabled, created_ms, updated_ms
		 FROM gitops_repo ORDER BY created_ms DESC`)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]GitOpsRepo, 0)
	for rows.Next() {
		r, sErr := scanGitOpsRepo(rows)
		if sErr != nil {
			return nil, sErr
		}
		out = append(out, r)
	}
	return out, rows.Err()
}

// GetGitOpsRepoByID returns one GitOps repository binding.
func (s *Store) GetGitOpsRepoByID(ctx context.Context, id string) (GitOpsRepo, error) {
	r, err := scanGitOpsRepo(s.queryRow(ctx,
		`SELECT id, repo_name, provider, repo_url, target_branch, sql_path_glob, asset_id, database_name, schema_name,
		        webhook_secret, comment_api_token, auto_create_ticket, enabled, created_ms, updated_ms
		 FROM gitops_repo WHERE id = ?`, id))
	if errors.Is(err, sql.ErrNoRows) {
		return GitOpsRepo{}, ErrNotFound
	}
	return r, err
}

func scanGitOpsRepo(row interface{ Scan(...any) error }) (GitOpsRepo, error) {
	var r GitOpsRepo
	var repoURL, dbName, schemaName, whSec, apiTok sql.NullString
	var autoTkt, enabled int
	if err := row.Scan(
		&r.ID, &r.RepoName, &r.Provider, &repoURL, &r.TargetBranch, &r.SQLPathGlob, &r.AssetID,
		&dbName, &schemaName, &whSec, &apiTok, &autoTkt, &enabled, &r.CreatedMs, &r.UpdatedMs,
	); err != nil {
		return GitOpsRepo{}, err
	}
	r.RepoURL = repoURL.String
	r.DatabaseName = dbName.String
	r.SchemaName = schemaName.String
	r.WebhookSecret = whSec.String
	r.CommentAPIToken = apiTok.String
	r.AutoCreateTicket = autoTkt == 1
	r.Enabled = enabled == 1
	return r, nil
}

// SaveGitOpsRepo inserts or updates a GitOps repository binding.
func (s *Store) SaveGitOpsRepo(ctx context.Context, r GitOpsRepo) (GitOpsRepo, error) {
	now := time.Now().UnixMilli()
	if r.TargetBranch == "" {
		r.TargetBranch = "main"
	}
	if r.SQLPathGlob == "" {
		r.SQLPathGlob = "*.sql"
	}
	if r.Provider == "" {
		r.Provider = "github"
	}
	if r.ID == "" {
		r.ID = NewUUIDv7()
		r.CreatedMs = now
		r.UpdatedMs = now
		_, err := s.execWrite(ctx,
			`INSERT INTO gitops_repo (id, repo_name, provider, repo_url, target_branch, sql_path_glob, asset_id, database_name, schema_name, webhook_secret, comment_api_token, auto_create_ticket, enabled, created_ms, updated_ms)
			 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
			r.ID, r.RepoName, r.Provider, nullStr(r.RepoURL), r.TargetBranch, r.SQLPathGlob, r.AssetID,
			nullStr(r.DatabaseName), nullStr(r.SchemaName), nullStr(r.WebhookSecret), nullStr(r.CommentAPIToken),
			boolToSmallInt(r.AutoCreateTicket), boolToSmallInt(r.Enabled), r.CreatedMs, r.UpdatedMs,
		)
		return r, err
	}
	r.UpdatedMs = now
	res, err := s.execWrite(ctx,
		`UPDATE gitops_repo SET repo_name = ?, provider = ?, repo_url = ?, target_branch = ?, sql_path_glob = ?, asset_id = ?, database_name = ?, schema_name = ?, webhook_secret = ?, comment_api_token = ?, auto_create_ticket = ?, enabled = ?, updated_ms = ? WHERE id = ?`,
		r.RepoName, r.Provider, nullStr(r.RepoURL), r.TargetBranch, r.SQLPathGlob, r.AssetID,
		nullStr(r.DatabaseName), nullStr(r.SchemaName), nullStr(r.WebhookSecret), nullStr(r.CommentAPIToken),
		boolToSmallInt(r.AutoCreateTicket), boolToSmallInt(r.Enabled), r.UpdatedMs, r.ID,
	)
	if err != nil {
		return GitOpsRepo{}, err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return GitOpsRepo{}, ErrNotFound
	}
	return r, nil
}

// DeleteGitOpsRepo deletes a GitOps repository binding.
func (s *Store) DeleteGitOpsRepo(ctx context.Context, id string) error {
	res, err := s.execWrite(ctx, "DELETE FROM gitops_repo WHERE id = ?", id)
	if err != nil {
		return err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return ErrNotFound
	}
	return nil
}

// CreateGitOpsRun inserts a GitOps pipeline run history row.
func (s *Store) CreateGitOpsRun(ctx context.Context, run GitOpsRun) (GitOpsRun, error) {
	if run.ID == "" {
		run.ID = NewUUIDv7()
	}
	if run.CreatedMs == 0 {
		run.CreatedMs = time.Now().UnixMilli()
	}
	_, err := s.execWrite(ctx,
		`INSERT INTO gitops_run (id, repo_id, repo_name, event_type, branch, commit_sha, pr_number, actor_name, files_count, policy_status, summary, report_json, ticket_id, ticket_no, created_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		run.ID, run.RepoID, run.RepoName, run.EventType, nullStr(run.Branch), nullStr(run.CommitSHA),
		nullStr(run.PRNumber), nullStr(run.ActorName), run.FilesCount, run.PolicyStatus, nullStr(run.Summary),
		rawJSONOr(run.ReportJSON, "{}"), nullStr(run.TicketID), nullStr(run.TicketNo), run.CreatedMs,
	)
	return run, err
}

// ListGitOpsRuns returns recent GitOps pipeline runs (optionally filtered by repoID).
func (s *Store) ListGitOpsRuns(ctx context.Context, repoID string, limit int) ([]GitOpsRun, error) {
	if limit <= 0 || limit > 200 {
		limit = 50
	}
	q := `SELECT id, repo_id, repo_name, event_type, branch, commit_sha, pr_number, actor_name, files_count, policy_status, summary, report_json, ticket_id, ticket_no, created_ms FROM gitops_run`
	var args []any
	if repoID != "" {
		q += " WHERE repo_id = ?"
		args = append(args, repoID)
	}
	q += " ORDER BY created_ms DESC" + s.dialect.paginateSQL(limit, 0)
	rows, err := s.queryRows(ctx, q, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]GitOpsRun, 0)
	for rows.Next() {
		var r GitOpsRun
		var branch, sha, pr, actor, summary, reportRaw, tktID, tktNo sql.NullString
		if err := rows.Scan(&r.ID, &r.RepoID, &r.RepoName, &r.EventType, &branch, &sha, &pr, &actor, &r.FilesCount, &r.PolicyStatus, &summary, &reportRaw, &tktID, &tktNo, &r.CreatedMs); err != nil {
			return nil, err
		}
		r.Branch = branch.String
		r.CommitSHA = sha.String
		r.PRNumber = pr.String
		r.ActorName = actor.String
		r.Summary = summary.String
		r.ReportJSON = json.RawMessage(reportRaw.String)
		r.TicketID = tktID.String
		r.TicketNo = tktNo.String
		out = append(out, r)
	}
	return out, rows.Err()
}

// ListPamPolicies returns configured privileged account rotation policies.
func (s *Store) ListPamPolicies(ctx context.Context) ([]PamRotationPolicy, error) {
	rows, err := s.queryRows(ctx,
		`SELECT id, asset_id, account_name, rotation_days, password_length, kick_sessions, enabled, last_rotated_ms, last_status, last_error, next_due_ms, created_ms, updated_ms
		 FROM pam_rotation_policy ORDER BY created_ms DESC`)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]PamRotationPolicy, 0)
	for rows.Next() {
		p, sErr := scanPamPolicy(rows)
		if sErr != nil {
			return nil, sErr
		}
		out = append(out, p)
	}
	return out, rows.Err()
}

// GetPamPolicyByID fetches one PAM rotation policy.
func (s *Store) GetPamPolicyByID(ctx context.Context, id string) (PamRotationPolicy, error) {
	p, err := scanPamPolicy(s.queryRow(ctx,
		`SELECT id, asset_id, account_name, rotation_days, password_length, kick_sessions, enabled, last_rotated_ms, last_status, last_error, next_due_ms, created_ms, updated_ms
		 FROM pam_rotation_policy WHERE id = ?`, id))
	if errors.Is(err, sql.ErrNoRows) {
		return PamRotationPolicy{}, ErrNotFound
	}
	return p, err
}

func scanPamPolicy(row interface{ Scan(...any) error }) (PamRotationPolicy, error) {
	var p PamRotationPolicy
	var kick, enabled int
	var lastSt, lastErr sql.NullString
	if err := row.Scan(
		&p.ID, &p.AssetID, &p.AccountName, &p.RotationDays, &p.PasswordLength,
		&kick, &enabled, &p.LastRotatedMs, &lastSt, &lastErr, &p.NextDueMs, &p.CreatedMs, &p.UpdatedMs,
	); err != nil {
		return PamRotationPolicy{}, err
	}
	p.KickSessions = kick == 1
	p.Enabled = enabled == 1
	p.LastStatus = lastSt.String
	p.LastError = lastErr.String
	return p, nil
}

// SavePamPolicy inserts or updates a PAM password rotation policy.
func (s *Store) SavePamPolicy(ctx context.Context, p PamRotationPolicy) (PamRotationPolicy, error) {
	now := time.Now().UnixMilli()
	if p.RotationDays <= 0 {
		p.RotationDays = 30
	}
	if p.PasswordLength < 12 {
		p.PasswordLength = 20
	}
	if p.ID == "" {
		p.ID = NewUUIDv7()
		p.CreatedMs = now
		p.UpdatedMs = now
		if p.NextDueMs <= 0 {
			p.NextDueMs = now + int64(p.RotationDays)*24*3600*1000
		}
		_, err := s.execWrite(ctx,
			`INSERT INTO pam_rotation_policy (id, asset_id, account_name, rotation_days, password_length, kick_sessions, enabled, last_rotated_ms, last_status, last_error, next_due_ms, created_ms, updated_ms)
			 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
			p.ID, p.AssetID, p.AccountName, p.RotationDays, p.PasswordLength, boolToSmallInt(p.KickSessions),
			boolToSmallInt(p.Enabled), p.LastRotatedMs, nullStr(p.LastStatus), nullStr(p.LastError), p.NextDueMs, p.CreatedMs, p.UpdatedMs,
		)
		return p, err
	}
	p.UpdatedMs = now
	if p.NextDueMs <= 0 {
		base := p.LastRotatedMs
		if base <= 0 {
			base = now
		}
		p.NextDueMs = base + int64(p.RotationDays)*24*3600*1000
	}
	res, err := s.execWrite(ctx,
		`UPDATE pam_rotation_policy SET asset_id = ?, account_name = ?, rotation_days = ?, password_length = ?, kick_sessions = ?, enabled = ?, last_rotated_ms = ?, last_status = ?, last_error = ?, next_due_ms = ?, updated_ms = ? WHERE id = ?`,
		p.AssetID, p.AccountName, p.RotationDays, p.PasswordLength, boolToSmallInt(p.KickSessions),
		boolToSmallInt(p.Enabled), p.LastRotatedMs, nullStr(p.LastStatus), nullStr(p.LastError), p.NextDueMs, p.UpdatedMs, p.ID,
	)
	if err != nil {
		return PamRotationPolicy{}, err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return PamRotationPolicy{}, ErrNotFound
	}
	return p, nil
}

// DeletePamPolicy deletes a PAM rotation policy.
func (s *Store) DeletePamPolicy(ctx context.Context, id string) error {
	res, err := s.execWrite(ctx, "DELETE FROM pam_rotation_policy WHERE id = ?", id)
	if err != nil {
		return err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return ErrNotFound
	}
	return nil
}

// AppendPamRotationLog inserts an immutable PAM rotation audit entry.
func (s *Store) AppendPamRotationLog(ctx context.Context, l PamRotationLog) (PamRotationLog, error) {
	if l.ID == "" {
		l.ID = NewUUIDv7()
	}
	if l.RotatedMs == 0 {
		l.RotatedMs = time.Now().UnixMilli()
	}
	_, err := s.execWrite(ctx,
		`INSERT INTO pam_rotation_log (id, policy_id, asset_id, account_name, rot_status, verified, kicked_sessions, triggered_by, message, rotated_ms)
		 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		l.ID, l.PolicyID, l.AssetID, l.AccountName, l.Status, boolToSmallInt(l.Verified),
		l.KickedSessions, l.TriggeredBy, nullStr(l.Message), l.RotatedMs,
	)
	return l, err
}

// ListPamRotationLogs lists recent PAM password rotation history records.
func (s *Store) ListPamRotationLogs(ctx context.Context, policyID string, limit int) ([]PamRotationLog, error) {
	if limit <= 0 || limit > 200 {
		limit = 50
	}
	q := `SELECT id, policy_id, asset_id, account_name, rot_status, verified, kicked_sessions, triggered_by, message, rotated_ms FROM pam_rotation_log`
	var args []any
	if policyID != "" {
		q += " WHERE policy_id = ?"
		args = append(args, policyID)
	}
	q += " ORDER BY rotated_ms DESC" + s.dialect.paginateSQL(limit, 0)
	rows, err := s.queryRows(ctx, q, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]PamRotationLog, 0)
	for rows.Next() {
		var l PamRotationLog
		var verified int
		var msg sql.NullString
		if err := rows.Scan(&l.ID, &l.PolicyID, &l.AssetID, &l.AccountName, &l.Status, &verified, &l.KickedSessions, &l.TriggeredBy, &msg, &l.RotatedMs); err != nil {
			return nil, err
		}
		l.Verified = verified == 1
		l.Message = msg.String
		out = append(out, l)
	}
	return out, rows.Err()
}
