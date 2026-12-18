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

func (d Dialect) paginateSQL(limit, offset int) string {
	if limit <= 0 {
		limit = 50
	}
	if offset < 0 {
		offset = 0
	}
	if d == DialectOracle {
		return fmt.Sprintf(" OFFSET %d ROWS FETCH NEXT %d ROWS ONLY", offset, limit)
	}
	return fmt.Sprintf(" LIMIT %d OFFSET %d", limit, offset)
}

// CountUsers returns the total number of rows in sys_user.
func (s *Store) CountUsers(ctx context.Context) (int, error) {
	var cnt int
	err := s.queryRow(ctx, "SELECT COUNT(*) FROM sys_user").Scan(&cnt)
	return cnt, err
}

// BootstrapSuperAdmin atomically creates the first super-admin user if sys_user is empty.
func (s *Store) BootstrapSuperAdmin(ctx context.Context, username, displayName, email, pwHash string) (User, error) {
	var created User
	err := s.withWriteTx(ctx, func(tx *sql.Tx) error {
		var cnt int
		if err := tx.QueryRowContext(ctx, s.dialect.Rebind("SELECT COUNT(*) FROM sys_user")).Scan(&cnt); err != nil {
			return err
		}
		if cnt > 0 {
			return ErrConflict
		}
		var roleID string
		if err := tx.QueryRowContext(ctx, s.dialect.Rebind("SELECT id FROM sys_role WHERE role_code = ?"), "super_admin").Scan(&roleID); err != nil {
			return fmt.Errorf("find super_admin role: %w", err)
		}

		now := time.Now().UnixMilli()
		u := User{
			ID:          NewUUIDv7(),
			Username:    username,
			DisplayName: displayName,
			Email:       email,
			PwHash:      pwHash,
			AuthSource:  "local",
			IsActive:    true,
			CreatedMs:   now,
			UpdatedMs:   now,
		}
		if _, err := tx.ExecContext(ctx, s.dialect.Rebind(
			`INSERT INTO sys_user (id, username, display_name, email, pw_hash, auth_source, is_active, must_reset_pw, fail_attempts, locked_until_ms, created_ms, updated_ms)
			 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		), u.ID, u.Username, u.DisplayName, nullStr(u.Email), nullStr(u.PwHash), u.AuthSource, 1, 0, 0, 0, now, now); err != nil {
			return err
		}
		if _, err := tx.ExecContext(ctx, s.dialect.Rebind(
			`INSERT INTO sys_user_role (id, user_id, role_id, project_id, created_ms) VALUES (?, ?, ?, ?, ?)`,
		), NewUUIDv7(), u.ID, roleID, sql.NullString{}, now); err != nil {
			return err
		}
		created = u
		return nil
	})
	return created, err
}

func dedupeNonEmpty(items []string) []string {
	if len(items) == 0 {
		return nil
	}
	seen := make(map[string]struct{}, len(items))
	out := make([]string, 0, len(items))
	for _, raw := range items {
		v := strings.TrimSpace(raw)
		if v == "" {
			continue
		}
		if _, ok := seen[v]; ok {
			continue
		}
		seen[v] = struct{}{}
		out = append(out, v)
	}
	return out
}

// CreateUser inserts a new user and assigns global role IDs.
func (s *Store) CreateUser(ctx context.Context, u User, roleIDs []string) (User, error) {
	if u.ID == "" {
		u.ID = NewUUIDv7()
	}
	now := time.Now().UnixMilli()
	if u.CreatedMs == 0 {
		u.CreatedMs = now
	}
	u.UpdatedMs = now
	if u.AuthSource == "" {
		u.AuthSource = "local"
	}
	uniqueRoles := dedupeNonEmpty(roleIDs)

	err := s.withWriteTx(ctx, func(tx *sql.Tx) error {
		var existing string
		err := tx.QueryRowContext(ctx, s.dialect.Rebind("SELECT id FROM sys_user WHERE username = ?"), u.Username).Scan(&existing)
		if err == nil {
			return ErrConflict
		}
		if !errors.Is(err, sql.ErrNoRows) {
			return err
		}
		if _, err := tx.ExecContext(ctx, s.dialect.Rebind(
			`INSERT INTO sys_user (id, username, display_name, email, pw_hash, auth_source, is_active, must_reset_pw, fail_attempts, locked_until_ms, created_ms, updated_ms)
			 VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`,
		), u.ID, u.Username, u.DisplayName, nullStr(u.Email), nullStr(u.PwHash), u.AuthSource,
			boolToSmallInt(u.IsActive), boolToSmallInt(u.MustResetPw), u.FailAttempts, u.LockedUntilMs, u.CreatedMs, u.UpdatedMs); err != nil {
			return err
		}
		for _, rid := range uniqueRoles {
			if _, err := tx.ExecContext(ctx, s.dialect.Rebind(
				`INSERT INTO sys_user_role (id, user_id, role_id, project_id, created_ms) VALUES (?, ?, ?, ?, ?)`,
			), NewUUIDv7(), u.ID, rid, sql.NullString{}, now); err != nil {
				return err
			}
		}
		return nil
	})
	return u, err
}

const userSelectCols = `id, username, display_name, email, pw_hash, auth_source, is_active, must_reset_pw, fail_attempts, locked_until_ms, created_ms, updated_ms`

func scanUser(row interface{ Scan(...any) error }) (User, error) {
	var u User
	var email, pwHash sql.NullString
	var active, reset int
	err := row.Scan(
		&u.ID, &u.Username, &u.DisplayName, &email, &pwHash,
		&u.AuthSource, &active, &reset, &u.FailAttempts, &u.LockedUntilMs, &u.CreatedMs, &u.UpdatedMs,
	)
	if err != nil {
		return User{}, err
	}
	u.Email = email.String
	u.PwHash = pwHash.String
	u.IsActive = active == 1
	u.MustResetPw = reset == 1
	return u, nil
}

// GetUserByID fetches a user by primary key.
func (s *Store) GetUserByID(ctx context.Context, id string) (User, error) {
	u, err := scanUser(s.queryRow(ctx, "SELECT "+userSelectCols+" FROM sys_user WHERE id = ?", id))
	if errors.Is(err, sql.ErrNoRows) {
		return User{}, ErrNotFound
	}
	return u, err
}

// GetUserByUsername fetches a user by unique username.
func (s *Store) GetUserByUsername(ctx context.Context, username string) (User, error) {
	u, err := scanUser(s.queryRow(ctx, "SELECT "+userSelectCols+" FROM sys_user WHERE username = ?", username))
	if errors.Is(err, sql.ErrNoRows) {
		return User{}, ErrNotFound
	}
	return u, err
}

// ListUsers returns paginated users filtered optionally by username substring and active state.
func (s *Store) ListUsers(ctx context.Context, usernameFilter string, activeFilter *bool, limit, offset int) ([]User, error) {
	var conds []string
	var args []any
	if strings.TrimSpace(usernameFilter) != "" {
		conds = append(conds, "username LIKE ?")
		args = append(args, "%"+strings.TrimSpace(usernameFilter)+"%")
	}
	if activeFilter != nil {
		conds = append(conds, "is_active = ?")
		args = append(args, boolToSmallInt(*activeFilter))
	}
	q := "SELECT " + userSelectCols + " FROM sys_user"
	if len(conds) > 0 {
		q += " WHERE " + strings.Join(conds, " AND ")
	}
	q += " ORDER BY created_ms DESC" + s.dialect.paginateSQL(limit, offset)

	rows, err := s.queryRows(ctx, q, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]User, 0)
	for rows.Next() {
		u, err := scanUser(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, u)
	}
	if err := rows.Err(); err != nil {
		return nil, err
	}
	if err := s.PopulateUsersRoles(ctx, out); err != nil {
		return nil, err
	}
	return out, nil
}

// PopulateUsersRoles fills RoleIDs, RoleCodes, and RoleNames for the given user slice from sys_user_role.
func (s *Store) PopulateUsersRoles(ctx context.Context, users []User) error {
	if len(users) == 0 {
		return nil
	}
	placeholders := make([]string, len(users))
	args := make([]any, len(users))
	idxByUID := make(map[string]int, len(users))
	for i := range users {
		placeholders[i] = "?"
		args[i] = users[i].ID
		idxByUID[users[i].ID] = i
	}
	q := fmt.Sprintf(
		`SELECT ur.user_id, r.id, r.role_code, r.role_name
		 FROM sys_user_role ur
		 INNER JOIN sys_role r ON r.id = ur.role_id
		 WHERE ur.project_id IS NULL AND ur.user_id IN (%s)
		 ORDER BY r.is_builtin DESC, r.role_code ASC`,
		strings.Join(placeholders, ", "),
	)
	rows, err := s.queryRows(ctx, q, args...)
	if err != nil {
		return err
	}
	defer rows.Close()

	seenRoleByUID := make(map[string]map[string]struct{}, len(users))
	for rows.Next() {
		var uid, rid, code, name string
		if err := rows.Scan(&uid, &rid, &code, &name); err != nil {
			return err
		}
		idx, ok := idxByUID[uid]
		if !ok {
			continue
		}
		seen := seenRoleByUID[uid]
		if seen == nil {
			seen = make(map[string]struct{})
			seenRoleByUID[uid] = seen
		}
		if _, dup := seen[rid]; dup {
			continue
		}
		seen[rid] = struct{}{}
		users[idx].RoleIDs = append(users[idx].RoleIDs, rid)
		users[idx].RoleCodes = append(users[idx].RoleCodes, code)
		users[idx].RoleNames = append(users[idx].RoleNames, name)
	}
	return rows.Err()
}

// UpdateUser updates user profile, password hash, lockout state, and optional global role replacements.
func (s *Store) UpdateUser(ctx context.Context, u User, replaceRoles []string, replaceRolesFlag bool) error {
	u.UpdatedMs = time.Now().UnixMilli()
	uniqueRoles := dedupeNonEmpty(replaceRoles)
	return s.withWriteTx(ctx, func(tx *sql.Tx) error {
		res, err := tx.ExecContext(ctx, s.dialect.Rebind(
			`UPDATE sys_user SET display_name = ?, email = ?, pw_hash = ?, is_active = ?, must_reset_pw = ?, fail_attempts = ?, locked_until_ms = ?, updated_ms = ? WHERE id = ?`,
		), u.DisplayName, nullStr(u.Email), nullStr(u.PwHash), boolToSmallInt(u.IsActive), boolToSmallInt(u.MustResetPw), u.FailAttempts, u.LockedUntilMs, u.UpdatedMs, u.ID)
		if err != nil {
			return err
		}
		n, _ := res.RowsAffected()
		if n == 0 {
			return ErrNotFound
		}
		if replaceRolesFlag {
			if _, err := tx.ExecContext(ctx, s.dialect.Rebind("DELETE FROM sys_user_role WHERE user_id = ? AND project_id IS NULL"), u.ID); err != nil {
				return err
			}
			now := time.Now().UnixMilli()
			for _, rid := range uniqueRoles {
				if _, err := tx.ExecContext(ctx, s.dialect.Rebind(
					`INSERT INTO sys_user_role (id, user_id, role_id, project_id, created_ms) VALUES (?, ?, ?, ?, ?)`,
				), NewUUIDv7(), u.ID, rid, sql.NullString{}, now); err != nil {
					return err
				}
			}
		}
		return nil
	})
}

// RecordLoginFailure increments failed attempt counter and sets lockout timestamp if threshold reached.
func (s *Store) RecordLoginFailure(ctx context.Context, userID string, maxAttempts int, lockDurationMs int64) (int, int64, error) {
	var attempts int
	var lockedUntil int64
	err := s.withWriteTx(ctx, func(tx *sql.Tx) error {
		if err := tx.QueryRowContext(ctx, s.dialect.Rebind("SELECT fail_attempts FROM sys_user WHERE id = ?"), userID).Scan(&attempts); err != nil {
			return err
		}
		attempts++
		now := time.Now().UnixMilli()
		if attempts >= maxAttempts {
			lockedUntil = now + lockDurationMs
		}
		_, err := tx.ExecContext(ctx, s.dialect.Rebind("UPDATE sys_user SET fail_attempts = ?, locked_until_ms = ?, updated_ms = ? WHERE id = ?"),
			attempts, lockedUntil, now, userID)
		return err
	})
	return attempts, lockedUntil, err
}

// ResetLoginFailures clears fail_attempts and locked_until_ms after a successful login.
func (s *Store) ResetLoginFailures(ctx context.Context, userID string) error {
	_, err := s.execWrite(ctx, "UPDATE sys_user SET fail_attempts = 0, locked_until_ms = 0, updated_ms = ? WHERE id = ?", time.Now().UnixMilli(), userID)
	return err
}

// ListRoles returns all built-in and custom roles.
func (s *Store) ListRoles(ctx context.Context) ([]Role, error) {
	rows, err := s.queryRows(ctx, "SELECT id, role_code, role_name, is_builtin, perms_json, created_ms, updated_ms FROM sys_role ORDER BY is_builtin DESC, role_code ASC")
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]Role, 0)
	for rows.Next() {
		r, err := scanRole(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, r)
	}
	return out, rows.Err()
}

func scanRole(row interface{ Scan(...any) error }) (Role, error) {
	var r Role
	var builtin int
	var permsRaw string
	if err := row.Scan(&r.ID, &r.RoleCode, &r.RoleName, &builtin, &permsRaw, &r.CreatedMs, &r.UpdatedMs); err != nil {
		return Role{}, err
	}
	r.IsBuiltin = builtin == 1
	if permsRaw != "" {
		_ = json.Unmarshal([]byte(permsRaw), &r.Perms)
	}
	return r, nil
}

// GetRoleByID returns a role by ID.
func (s *Store) GetRoleByID(ctx context.Context, id string) (Role, error) {
	r, err := scanRole(s.queryRow(ctx, "SELECT id, role_code, role_name, is_builtin, perms_json, created_ms, updated_ms FROM sys_role WHERE id = ?", id))
	if errors.Is(err, sql.ErrNoRows) {
		return Role{}, ErrNotFound
	}
	return r, err
}

// GetRoleByCode returns a role by role_code.
func (s *Store) GetRoleByCode(ctx context.Context, code string) (Role, error) {
	r, err := scanRole(s.queryRow(ctx, "SELECT id, role_code, role_name, is_builtin, perms_json, created_ms, updated_ms FROM sys_role WHERE role_code = ?", code))
	if errors.Is(err, sql.ErrNoRows) {
		return Role{}, ErrNotFound
	}
	return r, err
}

// CreateRole inserts a custom RBAC role.
func (s *Store) CreateRole(ctx context.Context, r Role) (Role, error) {
	if r.ID == "" {
		r.ID = NewUUIDv7()
	}
	now := time.Now().UnixMilli()
	r.CreatedMs = now
	r.UpdatedMs = now
	r.IsBuiltin = false
	raw, err := json.Marshal(r.Perms)
	if err != nil {
		return Role{}, err
	}
	var existing string
	if err := s.queryRow(ctx, "SELECT id FROM sys_role WHERE role_code = ?", r.RoleCode).Scan(&existing); err == nil {
		return Role{}, ErrConflict
	}
	_, err = s.execWrite(ctx,
		"INSERT INTO sys_role (id, role_code, role_name, is_builtin, perms_json, created_ms, updated_ms) VALUES (?, ?, ?, ?, ?, ?, ?)",
		r.ID, r.RoleCode, r.RoleName, 0, string(raw), r.CreatedMs, r.UpdatedMs,
	)
	return r, err
}

// UpdateRole updates a role's name and permissions matrix.
func (s *Store) UpdateRole(ctx context.Context, r Role) error {
	raw, err := json.Marshal(r.Perms)
	if err != nil {
		return err
	}
	res, err := s.execWrite(ctx,
		"UPDATE sys_role SET role_name = ?, perms_json = ?, updated_ms = ? WHERE id = ?",
		r.RoleName, string(raw), time.Now().UnixMilli(), r.ID,
	)
	if err != nil {
		return err
	}
	if n, _ := res.RowsAffected(); n == 0 {
		return ErrNotFound
	}
	return nil
}

// ListUserRoles returns all role assignments for a user.
func (s *Store) ListUserRoles(ctx context.Context, userID string) ([]Role, error) {
	rows, err := s.queryRows(ctx,
		`SELECT r.id, r.role_code, r.role_name, r.is_builtin, r.perms_json, r.created_ms, r.updated_ms
		 FROM sys_role r INNER JOIN sys_user_role ur ON r.id = ur.role_id
		 WHERE ur.user_id = ?`, userID)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]Role, 0)
	for rows.Next() {
		r, err := scanRole(rows)
		if err != nil {
			return nil, err
		}
		out = append(out, r)
	}
	return out, rows.Err()
}

// ListUserIDsByRoleCode returns user IDs holding a given role code (optionally scoped to project or global).
func (s *Store) ListUserIDsByRoleCode(ctx context.Context, roleCode, projectID string) ([]string, error) {
	q := `SELECT ur.user_id FROM sys_user_role ur INNER JOIN sys_role r ON ur.role_id = r.id WHERE r.role_code = ?`
	args := []any{roleCode}
	if projectID != "" {
		q += ` AND (ur.project_id IS NULL OR ur.project_id = '' OR ur.project_id = ?)`
		args = append(args, projectID)
	}
	rows, err := s.queryRows(ctx, q, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	seen := map[string]bool{}
	ids := make([]string, 0)
	for rows.Next() {
		var uid string
		if err := rows.Scan(&uid); err != nil {
			return nil, err
		}
		if !seen[uid] {
			seen[uid] = true
			ids = append(ids, uid)
		}
	}
	return ids, rows.Err()
}

// CreateProject creates a project and optionally registers initial members.
func (s *Store) CreateProject(ctx context.Context, p Project, members []ProjectMember) (Project, error) {
	if p.ID == "" {
		p.ID = NewUUIDv7()
	}
	p.CreatedMs = time.Now().UnixMilli()
	err := s.withWriteTx(ctx, func(tx *sql.Tx) error {
		var existing string
		err := tx.QueryRowContext(ctx, s.dialect.Rebind("SELECT id FROM sys_project WHERE proj_code = ?"), p.ProjCode).Scan(&existing)
		if err == nil {
			return ErrConflict
		}
		if !errors.Is(err, sql.ErrNoRows) {
			return err
		}
		if _, err := tx.ExecContext(ctx, s.dialect.Rebind(
			"INSERT INTO sys_project (id, proj_code, proj_name, remark, created_ms) VALUES (?, ?, ?, ?, ?)",
		), p.ID, p.ProjCode, p.ProjName, nullStr(p.Remark), p.CreatedMs); err != nil {
			return err
		}
		for _, m := range members {
			if m.ID == "" {
				m.ID = NewUUIDv7()
			}
			scopeRaw, _ := json.Marshal(m.Scope)
			if _, err := tx.ExecContext(ctx, s.dialect.Rebind(
				"INSERT INTO sys_project_member (id, project_id, user_id, is_owner, scope_json, expire_ms) VALUES (?, ?, ?, ?, ?, ?)",
			), m.ID, p.ID, m.UserID, boolToSmallInt(m.IsOwner), string(scopeRaw), m.ExpireMs); err != nil {
				return err
			}
		}
		return nil
	})
	return p, err
}

// ListProjects returns all projects (or filtered to projects where userID is an active member if userID != "").
func (s *Store) ListProjects(ctx context.Context, userID string, nowMs int64) ([]Project, error) {
	var rows *sql.Rows
	var err error
	if userID == "" {
		rows, err = s.queryRows(ctx, "SELECT id, proj_code, proj_name, remark, created_ms FROM sys_project ORDER BY created_ms DESC")
	} else {
		rows, err = s.queryRows(ctx,
			`SELECT p.id, p.proj_code, p.proj_name, p.remark, p.created_ms
			 FROM sys_project p INNER JOIN sys_project_member m ON p.id = m.project_id
			 WHERE m.user_id = ? AND (m.expire_ms = 0 OR m.expire_ms > ?)
			 ORDER BY p.created_ms DESC`, userID, nowMs)
	}
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := make([]Project, 0)
	for rows.Next() {
		var p Project
		var remark sql.NullString
		if err := rows.Scan(&p.ID, &p.ProjCode, &p.ProjName, &remark, &p.CreatedMs); err != nil {
			return nil, err
		}
		p.Remark = remark.String
		out = append(out, p)
	}
	return out, rows.Err()
}

// UpsertProjectMember adds or updates a project membership with scope and JIT expiry.
func (s *Store) UpsertProjectMember(ctx context.Context, m ProjectMember) (ProjectMember, error) {
	scopeRaw, err := json.Marshal(m.Scope)
	if err != nil {
		return ProjectMember{}, err
	}
	err = s.withWriteTx(ctx, func(tx *sql.Tx) error {
		var existingID string
		err := tx.QueryRowContext(ctx, s.dialect.Rebind("SELECT id FROM sys_project_member WHERE project_id = ? AND user_id = ?"), m.ProjectID, m.UserID).Scan(&existingID)
		if err == nil {
			m.ID = existingID
			_, err = tx.ExecContext(ctx, s.dialect.Rebind(
				"UPDATE sys_project_member SET is_owner = ?, scope_json = ?, expire_ms = ? WHERE id = ?",
			), boolToSmallInt(m.IsOwner), string(scopeRaw), m.ExpireMs, existingID)
			return err
		}
		if !errors.Is(err, sql.ErrNoRows) {
			return err
		}
		if m.ID == "" {
			m.ID = NewUUIDv7()
		}
		_, err = tx.ExecContext(ctx, s.dialect.Rebind(
			"INSERT INTO sys_project_member (id, project_id, user_id, is_owner, scope_json, expire_ms) VALUES (?, ?, ?, ?, ?, ?)",
		), m.ID, m.ProjectID, m.UserID, boolToSmallInt(m.IsOwner), string(scopeRaw), m.ExpireMs)
		return err
	})
	return m, err
}

// GetProjectMember returns a user's membership in a project if present.
func (s *Store) GetProjectMember(ctx context.Context, projectID, userID string) (ProjectMember, error) {
	var m ProjectMember
	var isOwner int
	var scopeRaw sql.NullString
	err := s.queryRow(ctx,
		"SELECT id, project_id, user_id, is_owner, scope_json, expire_ms FROM sys_project_member WHERE project_id = ? AND user_id = ?",
		projectID, userID,
	).Scan(&m.ID, &m.ProjectID, &m.UserID, &isOwner, &scopeRaw, &m.ExpireMs)
	if errors.Is(err, sql.ErrNoRows) {
		return ProjectMember{}, ErrNotFound
	}
	if err != nil {
		return ProjectMember{}, err
	}
	m.IsOwner = isOwner == 1
	if scopeRaw.Valid && scopeRaw.String != "" {
		_ = json.Unmarshal([]byte(scopeRaw.String), &m.Scope)
	}
	return m, nil
}

// ListProjectOwners returns user IDs marked as owner for the project.
func (s *Store) ListProjectOwners(ctx context.Context, projectID string) ([]string, error) {
	rows, err := s.queryRows(ctx, "SELECT user_id FROM sys_project_member WHERE project_id = ? AND is_owner = 1", projectID)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	ids := make([]string, 0)
	for rows.Next() {
		var uid string
		if err := rows.Scan(&uid); err != nil {
			return nil, err
		}
		ids = append(ids, uid)
	}
	return ids, rows.Err()
}

// GetSetting retrieves a JSON/string setting by key from sys_setting.
func (s *Store) GetSetting(ctx context.Context, key string) (string, error) {
	var val string
	err := s.queryRow(ctx, "SELECT setting_val FROM sys_setting WHERE setting_key = ?", key).Scan(&val)
	if errors.Is(err, sql.ErrNoRows) {
		return "", ErrNotFound
	}
	return val, err
}

// SetSetting upserts a setting key/value into sys_setting.
func (s *Store) SetSetting(ctx context.Context, key, val string) error {
	now := time.Now().UnixMilli()
	return s.withWriteTx(ctx, func(tx *sql.Tx) error {
		var existing string
		err := tx.QueryRowContext(ctx, s.dialect.Rebind("SELECT setting_key FROM sys_setting WHERE setting_key = ?"), key).Scan(&existing)
		if err == nil {
			_, err = tx.ExecContext(ctx, s.dialect.Rebind("UPDATE sys_setting SET setting_val = ?, updated_ms = ? WHERE setting_key = ?"), val, now, key)
			return err
		}
		if !errors.Is(err, sql.ErrNoRows) {
			return err
		}
		_, err = tx.ExecContext(ctx, s.dialect.Rebind("INSERT INTO sys_setting (setting_key, setting_val, updated_ms) VALUES (?, ?, ?)"), key, val, now)
		return err
	})
}
