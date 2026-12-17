// Package rbac implements Quesail's 4-layer RBAC enforcement and dynamic PII masking.
package rbac

import (
	"context"
	"errors"
	"net/http"
	"path"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/auth"
	"github.com/quesail/quesail/services/web-api/internal/db"
)

type ctxKey struct{}

// Principal captures the authenticated user and merged 4-layer permission profile.
type Principal struct {
	User         db.User              `json:"user"`
	Roles        []db.Role            `json:"roles"`
	IsSuperAdmin bool                 `json:"isSuperAdmin"`
	Menus        map[string]bool      `json:"-"`
	Capabilities map[string]bool      `json:"-"`
	MenuList     []string             `json:"menus"`
	CapList      []string             `json:"capabilities"`
	MaskingRules []db.PiiMaskRuleSpec `json:"maskingRules"`
}

// HasMenu checks Layer 1 menu access.
func (p *Principal) HasMenu(menu string) bool {
	if p == nil {
		return false
	}
	return p.IsSuperAdmin || p.Menus[menu]
}

// HasCapability checks Layer 1/3 capability access.
func (p *Principal) HasCapability(cap string) bool {
	if p == nil {
		return false
	}
	return p.IsSuperAdmin || p.Capabilities[cap]
}

// FromContext retrieves the authenticated Principal attached by middleware.
func FromContext(ctx context.Context) (*Principal, bool) {
	p, ok := ctx.Value(ctxKey{}).(*Principal)
	return p, ok && p != nil
}

// WithPrincipal injects a Principal into context (also useful for unit tests).
func WithPrincipal(ctx context.Context, p *Principal) context.Context {
	return context.WithValue(ctx, ctxKey{}, p)
}

// Enforcer evaluates 4-layer RBAC against the metadata store.
type Enforcer struct {
	store          *db.Store
	auth           *auth.Service
	ticketRedeemer func(string) (string, bool)
}

// SetTicketRedeemer configures single-use WebSocket ticket verification on AuthenticateRequest.
func (e *Enforcer) SetTicketRedeemer(fn func(string) (string, bool)) {
	e.ticketRedeemer = fn
}

// NewEnforcer constructs an RBAC Enforcer.
func NewEnforcer(store *db.Store, authSvc *auth.Service) *Enforcer {
	return &Enforcer{store: store, auth: authSvc}
}

// LoadPrincipal loads a user's roles and merges menus, capabilities, and PII masking rules.
func (e *Enforcer) LoadPrincipal(ctx context.Context, userID string) (*Principal, error) {
	u, err := e.store.GetUserByID(ctx, userID)
	if err != nil {
		return nil, err
	}
	if !u.IsActive {
		return nil, auth.ErrAccountDisabled
	}
	roles, err := e.store.ListUserRoles(ctx, userID)
	if err != nil {
		return nil, err
	}
	p := &Principal{
		User:         u,
		Roles:        roles,
		Menus:        map[string]bool{},
		Capabilities: map[string]bool{},
	}
	seenRules := map[string]bool{}
	for _, r := range roles {
		if r.RoleCode == "super_admin" {
			p.IsSuperAdmin = true
		}
		for _, m := range r.Perms.Menus {
			if !p.Menus[m] {
				p.Menus[m] = true
				p.MenuList = append(p.MenuList, m)
			}
		}
		for _, c := range r.Perms.Capabilities {
			if !p.Capabilities[c] {
				p.Capabilities[c] = true
				p.CapList = append(p.CapList, c)
			}
		}
		for _, rule := range r.Perms.MaskingRules {
			if !seenRules[rule.ID] && rule.Enabled {
				seenRules[rule.ID] = true
				p.MaskingRules = append(p.MaskingRules, rule)
			}
		}
	}
	// SuperAdmin/DBA with empty masking rules bypasses masking; non-superadmin users with no explicit masking
	// rules still receive no extra masking unless defined on their roles.
	if p.IsSuperAdmin {
		p.MaskingRules = nil
	}
	return p, nil
}

// CanAccessProject checks Layer 2 project membership & JIT expiry.
func (e *Enforcer) CanAccessProject(ctx context.Context, p *Principal, projectID string) (db.ProjectMember, bool, error) {
	if p == nil {
		return db.ProjectMember{}, false, nil
	}
	if p.IsSuperAdmin {
		return db.ProjectMember{ProjectID: projectID, UserID: p.User.ID, IsOwner: true}, true, nil
	}
	m, err := e.store.GetProjectMember(ctx, projectID, p.User.ID)
	if errors.Is(err, db.ErrNotFound) {
		return db.ProjectMember{}, false, nil
	}
	if err != nil {
		return db.ProjectMember{}, false, err
	}
	if m.ExpireMs > 0 && m.ExpireMs <= time.Now().UnixMilli() {
		return m, false, nil // JIT grant expired
	}
	return m, true, nil
}

// CanManageAllAssets reports whether principal has global asset-management privileges.
func CanManageAllAssets(p *Principal) bool {
	return p != nil && (p.IsSuperAdmin || p.HasCapability("assets:manage"))
}

// CanAccessAssetScope checks explicit user_asset_grant DB/Schema rules first, falling back to project membership.
func (e *Enforcer) CanAccessAssetScope(ctx context.Context, p *Principal, asset db.Asset, database, schema, table string) (bool, error) {
	if p == nil {
		return false, nil
	}
	if CanManageAllAssets(p) {
		return true, nil
	}
	grants, err := e.store.ListUserAssetGrants(ctx, p.User.ID, asset.ID, true, time.Now().UnixMilli())
	if err != nil {
		return false, err
	}
	if len(grants) > 0 {
		for _, g := range grants {
			if database != "" && g.DatabaseName != "*" && !matchWildcardList(database, []string{g.DatabaseName}) {
				continue
			}
			if schema != "" && g.SchemaName != "*" && !matchWildcardList(schema, []string{g.SchemaName}) {
				continue
			}
			return true, nil
		}
		return false, nil
	}

	m, ok, err := e.CanAccessProject(ctx, p, asset.ProjectID)
	if err != nil || !ok {
		return false, err
	}
	if database != "" && len(m.Scope.Databases) > 0 && !matchWildcardList(database, m.Scope.Databases) {
		return false, nil
	}
	if table != "" && len(m.Scope.Tables) > 0 && !matchWildcardList(table, m.Scope.Tables) {
		return false, nil
	}
	return true, nil
}

// CanAccessAsset checks Layer 2 project/asset scope and optional database/table wildcard constraints.
func (e *Enforcer) CanAccessAsset(ctx context.Context, p *Principal, asset db.Asset, database, table string) (bool, error) {
	return e.CanAccessAssetScope(ctx, p, asset, database, "", table)
}

// CanDirectWriteAssetScope determines whether a user may execute direct writes on
// a non-prod/non-readOnly asset in the given database/schema scope.
// Explicit write grants on an asset allow direct writes even when the role lacks blanket
// query:write_direct; read-only grants always block direct writes; assets without explicit
// grants fall back to the role's query:write_direct capability.
func (e *Enforcer) CanDirectWriteAssetScope(ctx context.Context, p *Principal, asset db.Asset, database, schema string) (bool, string, string) {
	if p == nil {
		return false, "unauthorized", "未登录或会话已过期"
	}
	if CanManageAllAssets(p) {
		return true, "", ""
	}
	grants, err := e.store.ListUserAssetGrants(ctx, p.User.ID, asset.ID, true, time.Now().UnixMilli())
	if err != nil {
		return false, "grant_check_failed", err.Error()
	}
	if len(grants) > 0 {
		for _, g := range grants {
			if database != "" && g.DatabaseName != "*" && !matchWildcardList(database, []string{g.DatabaseName}) {
				continue
			}
			if schema != "" && g.SchemaName != "*" && !matchWildcardList(schema, []string{g.SchemaName}) {
				continue
			}
			if strings.EqualFold(g.AccessMode, "write") || strings.EqualFold(g.AccessMode, "ddl") {
				return true, "", ""
			}
		}
		return false, "grant_read_only", "当前数据库或 Schema 仅授予只读权限，禁止直接写入"
	}
	if p.HasCapability("query:write_direct") {
		return true, "", ""
	}
	return false, "write_forbidden", "当前角色无权直接执行写操作，请提交变更工单"
}

// CanDirectDDLAssetScope determines whether a user may execute direct DDL statements against an asset.
// For non-admin users, direct DDL grants are strictly restricted to dev assets.
func (e *Enforcer) CanDirectDDLAssetScope(ctx context.Context, p *Principal, asset db.Asset, database, schema string) (bool, string, string) {
	if p == nil {
		return false, "unauthorized", "未登录或会话已过期"
	}
	if CanManageAllAssets(p) {
		return true, "", ""
	}
	if !strings.EqualFold(asset.EnvTier, "dev") {
		return false, "ddl_dev_only", "普通开发者的直接结构变更 (DDL) 权限仅限开发环境 (dev)，非开发环境请提交 DDL 结构变更工单审批"
	}
	grants, err := e.store.ListUserAssetGrants(ctx, p.User.ID, asset.ID, true, time.Now().UnixMilli())
	if err != nil {
		return false, "grant_check_failed", err.Error()
	}
	if len(grants) > 0 {
		for _, g := range grants {
			if database != "" && g.DatabaseName != "*" && !matchWildcardList(database, []string{g.DatabaseName}) {
				continue
			}
			if schema != "" && g.SchemaName != "*" && !matchWildcardList(schema, []string{g.SchemaName}) {
				continue
			}
			if strings.EqualFold(g.AccessMode, "ddl") {
				return true, "", ""
			}
		}
		return false, "grant_ddl_required", "当前数据库或 Schema 未授予结构变更 (DDL) 权限，请在「申请库权限」中申请开发环境 DDL 权限或提交 DDL 结构变更工单"
	}
	if p.HasCapability("query:write_direct") {
		return true, "", ""
	}
	return false, "ddl_forbidden", "当前角色无权直接执行 DDL 结构变更，请申请开发环境 DDL 权限或提交变更工单"
}

// CanWriteAssetScope checks whether explicit grants allow writing in the target database/schema.
func (e *Enforcer) CanWriteAssetScope(ctx context.Context, p *Principal, asset db.Asset, database, schema string) (bool, error) {
	if p == nil {
		return false, nil
	}
	if CanManageAllAssets(p) {
		return true, nil
	}
	grants, err := e.store.ListUserAssetGrants(ctx, p.User.ID, asset.ID, true, time.Now().UnixMilli())
	if err != nil {
		return false, err
	}
	if len(grants) == 0 {
		return true, nil
	}
	for _, g := range grants {
		if database != "" && g.DatabaseName != "*" && !matchWildcardList(database, []string{g.DatabaseName}) {
			continue
		}
		if schema != "" && g.SchemaName != "*" && !matchWildcardList(schema, []string{g.SchemaName}) {
			continue
		}
		if strings.EqualFold(g.AccessMode, "write") || strings.EqualFold(g.AccessMode, "ddl") {
			return true, nil
		}
	}
	return false, nil
}

// RestrictedSchemasForDB reports whether explicit grants restrict schemas for a specific database on an asset.
func (e *Enforcer) RestrictedSchemasForDB(ctx context.Context, p *Principal, asset db.Asset, database string) (bool, []string, error) {
	if p == nil || CanManageAllAssets(p) {
		return false, nil, nil
	}
	grants, err := e.store.ListUserAssetGrants(ctx, p.User.ID, asset.ID, true, time.Now().UnixMilli())
	if err != nil || len(grants) == 0 {
		return false, nil, err
	}
	seen := make(map[string]struct{})
	allowed := make([]string, 0)
	for _, g := range grants {
		if database != "" && g.DatabaseName != "*" && !matchWildcardList(database, []string{g.DatabaseName}) {
			continue
		}
		if g.SchemaName == "*" {
			return false, nil, nil
		}
		key := strings.ToLower(strings.TrimSpace(g.SchemaName))
		if key != "" {
			if _, ok := seen[key]; !ok {
				seen[key] = struct{}{}
				allowed = append(allowed, key)
			}
		}
	}
	if len(allowed) == 0 {
		return true, nil, nil
	}
	return true, allowed, nil
}

// AccessibleAssetIDsFromGrants returns all distinct asset IDs and summaries granted directly to the user.
func (e *Enforcer) AccessibleAssetIDsFromGrants(ctx context.Context, p *Principal) ([]string, map[string][]db.AssetGrantScope, error) {
	if p == nil {
		return nil, nil, nil
	}
	grants, err := e.store.ListUserAssetGrants(ctx, p.User.ID, "", true, time.Now().UnixMilli())
	if err != nil {
		return nil, nil, err
	}
	seen := make(map[string]struct{})
	ids := make([]string, 0)
	scopeMap := make(map[string][]db.AssetGrantScope)
	for _, g := range grants {
		if _, ok := seen[g.AssetID]; !ok {
			seen[g.AssetID] = struct{}{}
			ids = append(ids, g.AssetID)
		}
		scopeMap[g.AssetID] = append(scopeMap[g.AssetID], db.AssetGrantScope{
			DatabaseName: g.DatabaseName,
			SchemaName:   g.SchemaName,
			AccessMode:   g.AccessMode,
			ExpireMs:     g.ExpireMs,
		})
	}
	return ids, scopeMap, nil
}

// AccessibleProjectIDs returns all active project IDs for the principal (nil means all for super_admin).
func (e *Enforcer) AccessibleProjectIDs(ctx context.Context, p *Principal) ([]string, error) {
	if p.IsSuperAdmin {
		return nil, nil
	}
	projs, err := e.store.ListProjects(ctx, p.User.ID, time.Now().UnixMilli())
	if err != nil {
		return nil, err
	}
	ids := make([]string, 0, len(projs))
	for _, pr := range projs {
		ids = append(ids, pr.ID)
	}
	return ids, nil
}

// MatchWildcardList reports whether target matches any case-insensitive wildcard pattern.
func MatchWildcardList(target string, patterns []string) bool {
	return matchWildcardList(target, patterns)
}

func matchWildcardList(target string, patterns []string) bool {
	targetLower := strings.ToLower(strings.TrimSpace(target))
	for _, pat := range patterns {
		patLower := strings.ToLower(strings.TrimSpace(pat))
		if patLower == "*" || patLower == targetLower {
			return true
		}
		if matched, err := path.Match(patLower, targetLower); err == nil && matched {
			return true
		}
	}
	return false
}

// AuthenticateRequest extracts Bearer token or single-use ?ticket= (with legacy ?access_token= fallback),
// verifies credentials, and loads Principal.
func (e *Enforcer) AuthenticateRequest(r *http.Request) (*Principal, error) {
	token := ""
	authHdr := strings.TrimSpace(r.Header.Get("Authorization"))
	if strings.HasPrefix(strings.ToLower(authHdr), "bearer ") {
		token = strings.TrimSpace(authHdr[7:])
	}
	if token == "" && e.ticketRedeemer != nil {
		if ticket := strings.TrimSpace(r.URL.Query().Get("ticket")); ticket != "" {
			if userID, ok := e.ticketRedeemer(ticket); ok && userID != "" {
				return e.LoadPrincipal(r.Context(), userID)
			}
			return nil, auth.ErrInvalidToken
		}
	}
	if token == "" {
		token = strings.TrimSpace(r.URL.Query().Get("access_token"))
	}
	if token == "" {
		return nil, auth.ErrInvalidToken
	}
	claims, err := e.auth.ParseAccessToken(token)
	if err != nil {
		return nil, err
	}
	return e.LoadPrincipal(r.Context(), claims.UserID)
}

// Middleware wraps an HTTP handler requiring valid authentication, forced password reset completion, and optional capability.
func (e *Enforcer) Middleware(requiredCap string, next http.HandlerFunc) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		p, err := e.AuthenticateRequest(r)
		if err != nil {
			http.Error(w, `{"error":{"code":"unauthorized","message":"未登录或登录已过期"}}`, http.StatusUnauthorized)
			return
		}
		if p.User.MustResetPw {
			http.Error(w, `{"error":{"code":"password_change_required","message":"首次登录必须先修改初始密码后方可使用系统"}}`, http.StatusForbidden)
			return
		}
		if requiredCap != "" && !p.HasCapability(requiredCap) {
			http.Error(w, `{"error":{"code":"forbidden","message":"缺少执行该操作的权限"}}`, http.StatusForbidden)
			return
		}
		next(w, r.WithContext(WithPrincipal(r.Context(), p)))
	}
}

// MiddlewareAllowPasswordReset authenticates the request without blocking when MustResetPw is true.
func (e *Enforcer) MiddlewareAllowPasswordReset(next http.HandlerFunc) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		p, err := e.AuthenticateRequest(r)
		if err != nil {
			http.Error(w, `{"error":{"code":"unauthorized","message":"未登录或登录已过期"}}`, http.StatusUnauthorized)
			return
		}
		next(w, r.WithContext(WithPrincipal(r.Context(), p)))
	}
}
