package httpapi

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/notify"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

const settingKeyBreakGlassPolicy = "break_glass_policy"

// BreakGlassPolicy configures guardrails for emergency temporary elevation sessions.
type BreakGlassPolicy struct {
	Enabled                bool     `json:"enabled"`
	MaxDurationMinutes     int      `json:"maxDurationMinutes"`
	DefaultDurationMinutes int      `json:"defaultDurationMinutes"`
	AllowedRoleCodes       []string `json:"allowedRoleCodes"`
	RequireMFAIfEnabled    bool     `json:"requireMfaIfEnabled"`
	AllowProdWrite         bool     `json:"allowProdWrite"`
	AllowProdDDL           bool     `json:"allowProdDdl"`
	AllowUnmask            bool     `json:"allowUnmask"`
}

func defaultBreakGlassPolicy() BreakGlassPolicy {
	return BreakGlassPolicy{
		Enabled:                true,
		MaxDurationMinutes:     120,
		DefaultDurationMinutes: 30,
		AllowedRoleCodes:       []string{"super_admin", "dba", "project_owner", "developer"},
		RequireMFAIfEnabled:    true,
		AllowProdWrite:         true,
		AllowProdDDL:           false,
		AllowUnmask:            true,
	}
}

func (s *Server) loadBreakGlassPolicy(ctx context.Context) BreakGlassPolicy {
	def := defaultBreakGlassPolicy()
	if s.store == nil {
		return def
	}
	raw, err := s.store.GetSetting(ctx, settingKeyBreakGlassPolicy)
	if err != nil || strings.TrimSpace(raw) == "" {
		return def
	}
	var pol BreakGlassPolicy
	if json.Unmarshal([]byte(raw), &pol) != nil {
		return def
	}
	if pol.MaxDurationMinutes <= 0 {
		pol.MaxDurationMinutes = def.MaxDurationMinutes
	}
	if pol.DefaultDurationMinutes <= 0 {
		pol.DefaultDurationMinutes = def.DefaultDurationMinutes
	}
	return pol
}

func (s *Server) activeBreakGlassFor(ctx context.Context, userID, assetID, dbName, schemaName, neededScope string) (*db.BreakGlassSession, bool) {
	if s.store == nil || userID == "" || assetID == "" {
		return nil, false
	}
	list, err := s.store.ListActiveBreakGlassForUserAsset(ctx, userID, assetID, time.Now().UnixMilli())
	if err != nil || len(list) == 0 {
		return nil, false
	}
	need := strings.ToLower(strings.TrimSpace(neededScope))
	for i := range list {
		sess := list[i]
		if dbName != "" && sess.DatabaseName != "" && sess.DatabaseName != "*" && !strings.EqualFold(sess.DatabaseName, dbName) {
			continue
		}
		if schemaName != "" && sess.SchemaName != "" && sess.SchemaName != "*" && !strings.EqualFold(sess.SchemaName, schemaName) {
			continue
		}
		scopes := strings.Split(strings.ToLower(sess.AccessScope), ",")
		for _, sc := range scopes {
			sClean := strings.TrimSpace(sc)
			if sClean == need || (need == "write" && sClean == "ddl") {
				cp := sess
				return &cp, true
			}
		}
	}
	return nil, false
}

func (s *Server) handleGetBreakGlassPolicy(w http.ResponseWriter, r *http.Request) {
	pol := s.loadBreakGlassPolicy(r.Context())
	writeJSON(w, http.StatusOK, map[string]any{"policy": pol})
}

func (s *Server) handleSaveBreakGlassPolicy(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var pol BreakGlassPolicy
	if err := decodeJSON(r, &pol); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if pol.MaxDurationMinutes <= 0 || pol.MaxDurationMinutes > 1440 {
		pol.MaxDurationMinutes = 120
	}
	if pol.DefaultDurationMinutes <= 0 || pol.DefaultDurationMinutes > pol.MaxDurationMinutes {
		pol.DefaultDurationMinutes = 30
	}
	raw, _ := json.Marshal(pol)
	if err := s.store.SetSetting(r.Context(), settingKeyBreakGlassPolicy, string(raw)); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "governance", "save_break_glass_policy", "high", clientIP(r), pol)
	writeJSON(w, http.StatusOK, map[string]any{"policy": pol})
}

func (s *Server) handleListBreakGlassSessions(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	limit, offset := parseLimitOffset(r, 100)
	isAdmin := p.IsSuperAdmin || p.HasCapability("policies:manage") || p.HasCapability("audit:read") || p.HasCapability("users:manage")
	userFilter := r.URL.Query().Get("userId")
	if !isAdmin || r.URL.Query().Get("mine") == "true" {
		userFilter = p.User.ID
	}
	items, err := s.store.ListBreakGlassSessions(r.Context(), db.BreakGlassFilter{
		UserID:       userFilter,
		AssetID:      r.URL.Query().Get("assetId"),
		SessionState: r.URL.Query().Get("state"),
		ReviewState:  r.URL.Query().Get("reviewState"),
		Limit:        limit,
		Offset:       offset,
	})
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleMyActiveBreakGlass(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	now := time.Now().UnixMilli()
	sessions, err := s.store.ListActiveBreakGlassForUserAsset(r.Context(), p.User.ID, r.URL.Query().Get("assetId"), now)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	grants, _ := s.store.ListUserAssetGrants(r.Context(), p.User.ID, r.URL.Query().Get("assetId"), true, now)
	var expiringGrants []db.UserAssetGrant
	for _, g := range grants {
		if g.ExpireMs > 0 {
			expiringGrants = append(expiringGrants, g)
		}
	}
	mfaRequired := false
	if pol := s.loadBreakGlassPolicy(r.Context()); pol.RequireMFAIfEnabled {
		if mfa, mErr := s.store.GetUserMFA(r.Context(), p.User.ID); mErr == nil && mfa.Enabled {
			mfaRequired = true
		}
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"sessions":       sessions,
		"expiringGrants": expiringGrants,
		"mfaRequired":    mfaRequired,
	})
}

func (s *Server) handleActivateBreakGlass(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	pol := s.loadBreakGlassPolicy(r.Context())
	if !pol.Enabled {
		writeError(w, http.StatusForbidden, "break_glass_disabled", "平台已关闭紧急临时提权通道")
		return
	}

	// Check role eligibility
	if !p.IsSuperAdmin && len(pol.AllowedRoleCodes) > 0 {
		allowed := false
		userCodes := extractRoleCodes(p)
		for _, uc := range userCodes {
			for _, ac := range pol.AllowedRoleCodes {
				if strings.EqualFold(uc, ac) {
					allowed = true
					break
				}
			}
			if allowed {
				break
			}
		}
		if !allowed {
			writeError(w, http.StatusForbidden, "role_forbidden", "当前角色不在允许发起紧急通道的名单内")
			return
		}
	}

	var req struct {
		AssetID         string   `json:"assetId"`
		DatabaseName    string   `json:"databaseName"`
		SchemaName      string   `json:"schemaName"`
		Scopes          []string `json:"scopes"` // write | ddl | unmask
		AccessScope     string   `json:"accessScope"`
		DurationMinutes int      `json:"durationMinutes"`
		IncidentRef     string   `json:"incidentRef"`
		Reason          string   `json:"reason"`
		MFACode         string   `json:"mfaCode"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.AssetID) == "" {
		writeError(w, http.StatusBadRequest, "missing_asset", "请选择需要紧急提权的数据源")
		return
	}
	asset, ok := s.loadAuthorizedAsset(w, r, req.AssetID, req.DatabaseName, "")
	if !ok {
		return
	}
	if len([]rune(strings.TrimSpace(req.Reason))) < 8 {
		writeError(w, http.StatusBadRequest, "reason_too_short", "请填写详细的故障单号或应急处置说明 (至少 8 个字)")
		return
	}
	incidentRef := strings.TrimSpace(req.IncidentRef)
	if incidentRef == "" {
		incidentRef = "INC-EMERGENCY"
	}

	scopeList := req.Scopes
	if len(scopeList) == 0 && strings.TrimSpace(req.AccessScope) != "" {
		scopeList = strings.Split(req.AccessScope, ",")
	}
	if len(scopeList) == 0 {
		scopeList = []string{"write"}
	}
	cleanScopes := make([]string, 0, len(scopeList))
	hasWrite, hasDDL, hasUnmask := false, false, false
	for _, sc := range scopeList {
		switch strings.ToLower(strings.TrimSpace(sc)) {
		case "write":
			if !hasWrite {
				hasWrite = true
				cleanScopes = append(cleanScopes, "write")
			}
		case "ddl":
			if !hasDDL {
				hasDDL = true
				cleanScopes = append(cleanScopes, "ddl")
			}
		case "unmask":
			if !hasUnmask {
				hasUnmask = true
				cleanScopes = append(cleanScopes, "unmask")
			}
		}
	}
	if len(cleanScopes) == 0 {
		writeError(w, http.StatusBadRequest, "invalid_scope", "请至少选择一种紧急权限范围 (write / ddl / unmask)")
		return
	}
	if asset.EnvTier == "prod" {
		if hasWrite && !pol.AllowProdWrite {
			writeError(w, http.StatusForbidden, "prod_write_blocked", "安全策略禁止通过紧急通道获取生产库写入权限")
			return
		}
		if hasDDL && !pol.AllowProdDDL {
			writeError(w, http.StatusForbidden, "prod_ddl_blocked", "安全策略禁止通过紧急通道直接执行生产 DDL，请使用无锁变更或工单审批")
			return
		}
	}
	if hasUnmask && !pol.AllowUnmask {
		writeError(w, http.StatusForbidden, "unmask_blocked", "安全策略禁止通过紧急通道绕过敏感字段脱敏")
		return
	}

	mfaVerified := false
	if mfa, mErr := s.store.GetUserMFA(r.Context(), p.User.ID); mErr == nil && mfa.Enabled {
		if pol.RequireMFAIfEnabled || strings.TrimSpace(req.MFACode) != "" {
			if strings.TrimSpace(req.MFACode) == "" {
				if !s.requireSensitiveOpMFA(w, r, p, "激活临时提权通道") {
					return
				}
				mfaVerified = true
			} else {
				secBytes, dErr := s.vault.Decrypt(mfa.SecretBlob)
				if dErr != nil || !verifyTOTPCode(string(secBytes), req.MFACode, time.Now()) {
					writeError(w, http.StatusBadRequest, "invalid_totp", "MFA 动态验证码无效或已过期")
					return
				}
				mfaVerified = true
			}
		} else {
			if !s.requireSensitiveOpMFA(w, r, p, "激活临时提权通道") {
				return
			}
			mfaVerified = true
		}
	} else {
		if !s.requireSensitiveOpMFA(w, r, p, "激活临时提权通道") {
			return
		}
	}

	durMin := req.DurationMinutes
	if durMin <= 0 {
		durMin = pol.DefaultDurationMinutes
	}
	if durMin > pol.MaxDurationMinutes {
		durMin = pol.MaxDurationMinutes
	}
	now := time.Now().UnixMilli()
	expireMs := now + int64(durMin)*60*1000

	created, err := s.store.CreateBreakGlassSession(r.Context(), db.BreakGlassSession{
		UserID:       p.User.ID,
		Username:     p.User.Username,
		AssetID:      asset.ID,
		DatabaseName: firstString(firstString(strings.TrimSpace(req.DatabaseName), asset.DBName), "*"),
		SchemaName:   firstString(strings.TrimSpace(req.SchemaName), "*"),
		AccessScope:  strings.Join(cleanScopes, ","),
		IncidentRef:  incidentRef,
		Reason:       strings.TrimSpace(req.Reason),
		MFAVerified:  mfaVerified,
		StartedMs:    now,
		ExpireMs:     expireMs,
	})
	if err != nil {
		writeError(w, http.StatusInternalServerError, "create_failed", err.Error())
		return
	}

	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, asset.ID, asset.EnvTier, "break_glass", "break_glass_activated", "critical", clientIP(r), map[string]any{
		"sessionId":   created.ID,
		"sessionNo":   created.SessionNo,
		"scopes":      created.AccessScope,
		"incidentRef": created.IncidentRef,
		"durationMin": durMin,
		"mfaVerified": mfaVerified,
	})

	s.pushBreakGlassEvent(created, "activated")
	s.dispatchBreakGlassIMAlert(created, "break_glass.activated")
	writeJSON(w, http.StatusCreated, map[string]any{"session": created})
}

func (s *Server) handleRevokeBreakGlass(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	id := r.PathValue("sessionId")
	existing, err := s.store.GetBreakGlassSessionByID(r.Context(), id)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "紧急会话不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	isAdmin := p.IsSuperAdmin || p.HasCapability("policies:manage") || p.HasCapability("users:manage")
	if existing.UserID != p.User.ID && !isAdmin {
		writeError(w, http.StatusForbidden, "forbidden", "仅本人或管理员可终止紧急会话")
		return
	}
	updated, err := s.store.EndBreakGlassSession(r.Context(), id, "revoked", time.Now().UnixMilli())
	if errors.Is(err, db.ErrConflict) {
		writeJSON(w, http.StatusOK, map[string]any{"session": existing})
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "revoke_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, updated.AssetID, updated.EnvTier, "break_glass", "break_glass_revoked", "high", clientIP(r), map[string]any{
		"sessionNo": updated.SessionNo,
	})
	s.pushBreakGlassEvent(updated, "revoked")
	s.dispatchBreakGlassIMAlert(updated, "break_glass.revoked")
	writeJSON(w, http.StatusOK, map[string]any{"session": updated})
}

func (s *Server) handleBreakGlassAuditLogs(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	id := r.PathValue("sessionId")
	sess, err := s.store.GetBreakGlassSessionByID(r.Context(), id)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "紧急会话不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	isAdmin := p.IsSuperAdmin || p.HasCapability("policies:manage") || p.HasCapability("audit:read")
	if sess.UserID != p.User.ID && !isAdmin {
		writeError(w, http.StatusForbidden, "forbidden", "无权查看该紧急会话审计日志")
		return
	}
	toMs := sess.EndedMs
	if toMs <= 0 {
		toMs = sess.ExpireMs
	}
	logs, err := s.store.ListAuditLogs(r.Context(), db.AuditFilter{
		UserID:  sess.UserID,
		AssetID: sess.AssetID,
		FromMs:  sess.StartedMs,
		ToMs:    toMs + 1000,
		Limit:   200,
	})
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"session": sess,
		"items":   logs,
	})
}

func (s *Server) handleReviewBreakGlass(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !(p.IsSuperAdmin || p.HasCapability("policies:manage") || p.HasCapability("audit:read")) {
		writeError(w, http.StatusForbidden, "forbidden", "缺少应急提权审计复核权限")
		return
	}
	id := r.PathValue("sessionId")
	sess, err := s.store.GetBreakGlassSessionByID(r.Context(), id)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "紧急会话不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	if sess.UserID == p.User.ID && !p.IsSuperAdmin {
		writeError(w, http.StatusForbidden, "self_review_forbidden", "禁止复核本人发起的紧急通道操作，请由其他 DBA 或审计员复核")
		return
	}
	var req struct {
		Note string `json:"note"`
	}
	_ = decodeJSON(r, &req)
	updated, err := s.store.ReviewBreakGlassSession(r.Context(), id, p.User.ID, firstString(p.User.DisplayName, p.User.Username), strings.TrimSpace(req.Note), time.Now().UnixMilli())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "review_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, updated.AssetID, updated.EnvTier, "break_glass", "break_glass_reviewed", "medium", clientIP(r), map[string]any{
		"sessionNo": updated.SessionNo,
		"note":      updated.ReviewNote,
	})
	s.pushBreakGlassEvent(updated, "reviewed")
	writeJSON(w, http.StatusOK, map[string]any{"session": updated})
}

func (s *Server) pushBreakGlassEvent(sess db.BreakGlassSession, reason string) {
	if s.events == nil {
		return
	}
	payload := map[string]any{
		"sessionId":    sess.ID,
		"sessionNo":    sess.SessionNo,
		"userId":       sess.UserID,
		"assetId":      sess.AssetID,
		"sessionState": sess.SessionState,
		"reason":       reason,
	}
	s.events.PublishToUser(sess.UserID, "break_glass.updated", payload)
	s.events.PublishToUser(sess.UserID, "grants.updated", map[string]any{"assetId": sess.AssetID})
	s.events.Broadcast("break_glass.updated", payload)
}

func (s *Server) dispatchBreakGlassIMAlert(sess db.BreakGlassSession, evKind string) {
	if s.store == nil {
		return
	}
	go func() {
		ctx, cancel := context.WithTimeout(context.Background(), 6*time.Second)
		defer cancel()
		title := fmt.Sprintf("紧急通道已开启 [%s]", sess.SessionNo)
		sev := "critical"
		if evKind != "break_glass.activated" {
			title = fmt.Sprintf("紧急通道已结束 [%s] (%s)", sess.SessionNo, sess.SessionState)
			sev = "warning"
		}
		notify.DispatchEvent(ctx, s.store, notify.EventPayload{
			EventKind: evKind,
			RefID:     sess.SessionNo,
			Title:     title,
			Summary:   fmt.Sprintf("操作人 %s 对「%s」申请了 [%s] 临时权限，故障单/原因：%s", sess.Username, firstString(sess.AssetName, sess.AssetID), sess.AccessScope, sess.Reason),
			Severity:  sev,
			Fields: []notify.EventField{
				{Label: "环境", Value: firstString(sess.EnvTier, "-")},
				{Label: "故障单号", Value: sess.IncidentRef},
				{Label: "权限范围", Value: sess.AccessScope},
				{Label: "MFA 校验", Value: fmt.Sprintf("%v", sess.MFAVerified)},
			},
		})
	}()
}

// startEnterpriseSweeper periodically expires time-bound Break-Glass windows and ephemeral Wire Proxy tokens.
func (s *Server) startEnterpriseSweeper() {
	if s.store == nil {
		return
	}
	go func() {
		ticker := time.NewTicker(15 * time.Second)
		defer ticker.Stop()
		for {
			select {
			case <-s.bgCtx.Done():
				return
			case <-ticker.C:
				s.sweepExpiredPrivileges(s.bgCtx)
			}
		}
	}()
}

func (s *Server) sweepExpiredPrivileges(ctx context.Context) {
	if ctx.Err() != nil || s.store == nil {
		return
	}
	if ok, err := s.store.TryAcquireDistLock(ctx, "scheduler:privilege_sweeper", firstString(s.nodeID, "node-local"), 12000); err != nil || !ok {
		return
	}
	now := time.Now().UnixMilli()
	expiredBGs, err := s.store.ListExpiredActiveBreakGlass(ctx, now)
	if err == nil {
		for _, sess := range expiredBGs {
			if ended, eErr := s.store.EndBreakGlassSession(ctx, sess.ID, "expired", now); eErr == nil {
				if s.audit != nil {
					_ = s.audit.Record(ctx, ended.UserID, ended.Username, ended.AssetID, ended.EnvTier, "break_glass", "break_glass_expired", "medium", "sweeper", map[string]any{
						"sessionNo": ended.SessionNo,
					})
				}
				s.onBreakGlassExpired(ctx, ended, "jit-reaper")
				s.pushBreakGlassEvent(ended, "expired")
				s.dispatchBreakGlassIMAlert(ended, "break_glass.expired")
			}
		}
	}
	if expiredCnt, tErr := s.store.ExpireWireProxyTokens(ctx, now); tErr == nil && expiredCnt > 0 && s.events != nil {
		s.events.Broadcast("wire_proxy.updated", map[string]any{"expired": expiredCnt})
	}
	s.runScheduledPIIScanIfDue(ctx)
	s.sweepDuePamRotations(ctx)
	s.sweepDueBackupDrills(ctx)
}
