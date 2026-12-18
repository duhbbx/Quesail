package httpapi

import (
	"context"
	"encoding/csv"
	"encoding/json"
	"errors"
	"fmt"
	"net"
	"net/http"
	"regexp"
	"sort"
	"strconv"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/notify"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

const securityRiskPolicyKey = "security_risk_policy"

// SecurityPolicy controls IP allowlisting, MFA mandate, step-up MFA, and exfiltration alerting thresholds.
type SecurityPolicy struct {
	IPAllowlistEnabled       bool     `json:"ipAllowlistEnabled"`
	IPAllowlistCIDRs         []string `json:"ipAllowlistCidrs"`
	EnforceMfaForAdmins      bool     `json:"enforceMfaForAdmins"`
	EnforceMfaAllUsers       bool     `json:"enforceMfaAllUsers"`
	RequireMfaForSensitiveOps bool    `json:"requireMfaForSensitiveOps"`
	MfaStepUpTTLMinutes      int      `json:"mfaStepUpTtlMinutes"`
	ExportRateLimitPerHour   int      `json:"exportRateLimitPerHour"`
	MaxQueryRowsAlert        int      `json:"maxQueryRowsAlert"`
	NotifyChannelID          string   `json:"notifyChannelId,omitempty"`
}

func defaultSecurityPolicy() SecurityPolicy {
	return SecurityPolicy{
		IPAllowlistEnabled:        false,
		IPAllowlistCIDRs:          []string{},
		EnforceMfaForAdmins:       false,
		EnforceMfaAllUsers:        false,
		RequireMfaForSensitiveOps: false,
		MfaStepUpTTLMinutes:       15,
		ExportRateLimitPerHour:    20,
		MaxQueryRowsAlert:         50000,
	}
}

func (s *Server) loadSecurityPolicy(ctx context.Context) SecurityPolicy {
	pol := defaultSecurityPolicy()
	raw, err := s.store.GetSetting(ctx, securityRiskPolicyKey)
	if err == nil && strings.TrimSpace(raw) != "" {
		_ = json.Unmarshal([]byte(raw), &pol)
	}
	if pol.IPAllowlistCIDRs == nil {
		pol.IPAllowlistCIDRs = []string{}
	}
	if pol.MfaStepUpTTLMinutes <= 0 {
		pol.MfaStepUpTTLMinutes = 15
	}
	if pol.ExportRateLimitPerHour <= 0 {
		pol.ExportRateLimitPerHour = 20
	}
	if pol.MaxQueryRowsAlert <= 0 {
		pol.MaxQueryRowsAlert = 50000
	}
	return pol
}

func (s *Server) getUserStepUpValidUntil(userID string) time.Time {
	if s == nil || userID == "" {
		return time.Time{}
	}
	s.mfaStepUpMu.Lock()
	defer s.mfaStepUpMu.Unlock()
	if s.mfaStepUpUntil == nil {
		return time.Time{}
	}
	until := s.mfaStepUpUntil[userID]
	if until.IsZero() || time.Now().After(until) {
		delete(s.mfaStepUpUntil, userID)
		return time.Time{}
	}
	return until
}

func (s *Server) setUserStepUpValid(userID string, ttl time.Duration) time.Time {
	until := time.Now().Add(ttl)
	s.mfaStepUpMu.Lock()
	if s.mfaStepUpUntil == nil {
		s.mfaStepUpUntil = make(map[string]time.Time)
	}
	s.mfaStepUpUntil[userID] = until
	s.mfaStepUpMu.Unlock()
	return until
}

func (s *Server) handleGetMfaStepUpStatus(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	pol := s.loadSecurityPolicy(r.Context())
	mfa, err := s.store.GetUserMFA(r.Context(), p.User.ID)
	enrolled := err == nil && mfa.Enabled
	until := s.getUserStepUpValidUntil(p.User.ID)
	var untilMs int64
	if !until.IsZero() {
		untilMs = until.UnixMilli()
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"required":        pol.RequireMfaForSensitiveOps,
		"enrolled":        enrolled,
		"verified":        !until.IsZero(),
		"verifiedUntilMs": untilMs,
		"ttlMinutes":      pol.MfaStepUpTTLMinutes,
	})
}

func (s *Server) handleVerifyMfaStepUp(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		Code string `json:"code"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	mfa, err := s.store.GetUserMFA(r.Context(), p.User.ID)
	if errors.Is(err, db.ErrNotFound) || !mfa.Enabled {
		writeError(w, http.StatusForbidden, "mfa_enrollment_required", "当前账号尚未启用 MFA 绑定，请先前往「首选项 -> MFA 二次验证」完成绑定")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	secBytes, dErr := s.vault.Decrypt(mfa.SecretBlob)
	if dErr != nil || !verifyTOTPCode(string(secBytes), req.Code, time.Now()) {
		_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "auth", "mfa_step_up_failed", "high", clientIP(r), nil)
		writeError(w, http.StatusBadRequest, "invalid_totp", "动态验证码无效或已过期")
		return
	}
	pol := s.loadSecurityPolicy(r.Context())
	ttl := time.Duration(pol.MfaStepUpTTLMinutes) * time.Minute
	until := s.setUserStepUpValid(p.User.ID, ttl)
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "auth", "mfa_step_up", "medium", clientIP(r), map[string]any{
		"ttlMinutes": pol.MfaStepUpTTLMinutes,
	})
	writeJSON(w, http.StatusOK, map[string]any{
		"verified":        true,
		"verifiedUntilMs": until.UnixMilli(),
		"ttlMinutes":      pol.MfaStepUpTTLMinutes,
	})
}

// requireSensitiveOpMFA enforces step-up TOTP verification on critical operations when enabled by SecurityPolicy.
func (s *Server) requireSensitiveOpMFA(w http.ResponseWriter, r *http.Request, p *rbac.Principal, opLabel string) bool {
	if s == nil || p == nil {
		return true
	}
	pol := s.loadSecurityPolicy(r.Context())
	if !pol.RequireMfaForSensitiveOps {
		return true
	}
	mfa, err := s.store.GetUserMFA(r.Context(), p.User.ID)
	if errors.Is(err, db.ErrNotFound) || !mfa.Enabled {
		writeError(w, http.StatusForbidden, "mfa_enrollment_required",
			fmt.Sprintf("系统已开启敏感操作强 MFA 校验，执行「%s」前请先在个人首选项绑定并启用 TOTP MFA", opLabel))
		return false
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return false
	}
	if !s.getUserStepUpValidUntil(p.User.ID).IsZero() {
		return true
	}
	if hdrCode := strings.TrimSpace(r.Header.Get("X-MFA-Code")); hdrCode != "" {
		secBytes, dErr := s.vault.Decrypt(mfa.SecretBlob)
		if dErr == nil && verifyTOTPCode(string(secBytes), hdrCode, time.Now()) {
			s.setUserStepUpValid(p.User.ID, time.Duration(pol.MfaStepUpTTLMinutes)*time.Minute)
			return true
		}
		writeError(w, http.StatusForbidden, "mfa_required", "MFA 动态验证码无效，请重新输入")
		return false
	}
	writeError(w, http.StatusForbidden, "mfa_required",
		fmt.Sprintf("执行「%s」属于高风险敏感操作，请先完成 MFA 动态口令二次验证", opLabel))
	return false
}

func (s *Server) handleGetPublicProviders(w http.ResponseWriter, r *http.Request) {
	cfg, _ := s.auth.GetProviderConfig(r.Context())
	pol := s.loadSecurityPolicy(r.Context())
	authURL := ""
	if cfg.OIDC.Enabled && strings.TrimSpace(cfg.OIDC.Issuer) != "" {
		authURL = strings.TrimRight(strings.TrimSpace(cfg.OIDC.Issuer), "/") + "/authorize"
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"ldapEnabled":         cfg.LDAP.Enabled,
		"oidcEnabled":         cfg.OIDC.Enabled,
		"oidcAuthorizeUrl":    authURL,
		"oidcClientId":        cfg.OIDC.ClientID,
		"oidcRedirectUri":     cfg.OIDC.RedirectURI,
		"enforceMfaForAdmins": pol.EnforceMfaForAdmins,
		"enforceMfaAllUsers":  pol.EnforceMfaAllUsers,
	})
}

func parseAllowlistEntries(entries []string) ([]*net.IPNet, []net.IP, error) {
	var nets []*net.IPNet
	var ips []net.IP
	for _, raw := range entries {
		item := strings.TrimSpace(raw)
		if item == "" {
			continue
		}
		if strings.Contains(item, "/") {
			_, cidr, err := net.ParseCIDR(item)
			if err != nil {
				return nil, nil, fmt.Errorf("无效的 CIDR 网段: %s", item)
			}
			nets = append(nets, cidr)
		} else {
			ip := net.ParseIP(item)
			if ip == nil {
				return nil, nil, fmt.Errorf("无效的 IP 地址: %s", item)
			}
			ips = append(ips, ip)
		}
	}
	return nets, ips, nil
}

func isClientIPAllowed(ipStr string, cidrs []string) bool {
	ip := net.ParseIP(strings.TrimSpace(ipStr))
	if ip == nil {
		return false
	}
	nets, ips, err := parseAllowlistEntries(cidrs)
	if err != nil {
		return false
	}
	for _, n := range nets {
		if n.Contains(ip) {
			return true
		}
	}
	for _, allowedIP := range ips {
		if allowedIP.Equal(ip) {
			return true
		}
	}
	return false
}

func (s *Server) ipAllowlistMiddleware(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		p := r.URL.Path
		if !strings.HasPrefix(p, "/api/") || p == "/api/v1/health" {
			next.ServeHTTP(w, r)
			return
		}
		pol := s.loadSecurityPolicy(r.Context())
		if !pol.IPAllowlistEnabled || len(pol.IPAllowlistCIDRs) == 0 {
			next.ServeHTTP(w, r)
			return
		}
		ipStr := clientIP(r)
		if !isClientIPAllowed(ipStr, pol.IPAllowlistCIDRs) {
			_ = s.audit.Record(r.Context(), "", "anonymous", "", "", "security", "ip_allowlist_blocked", "high", ipStr, map[string]any{
				"path":   p,
				"method": r.Method,
			})
			writeError(w, http.StatusForbidden, "ip_not_allowed", fmt.Sprintf("当前来源 IP (%s) 不在平台访问白名单范围内", ipStr))
			return
		}
		next.ServeHTTP(w, r)
	})
}

func (s *Server) handleGetSecurityPolicy(w http.ResponseWriter, r *http.Request) {
	pol := s.loadSecurityPolicy(r.Context())
	writeJSON(w, http.StatusOK, map[string]any{
		"policy":      pol,
		"currentIp":   clientIP(r),
	})
}

func (s *Server) handlePutSecurityPolicy(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		SecurityPolicy
		Force bool `json:"force"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	cleanCIDRs := make([]string, 0, len(req.IPAllowlistCIDRs))
	for _, c := range req.IPAllowlistCIDRs {
		if t := strings.TrimSpace(c); t != "" {
			cleanCIDRs = append(cleanCIDRs, t)
		}
	}
	req.IPAllowlistCIDRs = cleanCIDRs
	if _, _, err := parseAllowlistEntries(cleanCIDRs); err != nil {
		writeError(w, http.StatusBadRequest, "invalid_cidr", err.Error())
		return
	}
	reqIP := clientIP(r)
	if req.IPAllowlistEnabled && len(cleanCIDRs) > 0 && !req.Force && !isClientIPAllowed(reqIP, cleanCIDRs) {
		writeError(w, http.StatusBadRequest, "self_lockout_guard",
			fmt.Sprintf("为防止锁死自身访问，启用白名单时请先包含当前 IP (%s)", reqIP))
		return
	}
	if req.MfaStepUpTTLMinutes <= 0 {
		req.MfaStepUpTTLMinutes = 15
	}
	if req.ExportRateLimitPerHour <= 0 {
		req.ExportRateLimitPerHour = 20
	}
	if req.MaxQueryRowsAlert <= 0 {
		req.MaxQueryRowsAlert = 50000
	}

	b, _ := json.Marshal(req.SecurityPolicy)
	if err := s.store.SetSetting(r.Context(), securityRiskPolicyKey, string(b)); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "rbac", "update_security_policy", "high", reqIP, map[string]any{
		"ipAllowlistEnabled":        req.IPAllowlistEnabled,
		"enforceMfaForAdmins":       req.EnforceMfaForAdmins,
		"enforceMfaAllUsers":        req.EnforceMfaAllUsers,
		"requireMfaForSensitiveOps": req.RequireMfaForSensitiveOps,
		"mfaStepUpTtlMinutes":       req.MfaStepUpTTLMinutes,
		"exportRateLimitPerHour":    req.ExportRateLimitPerHour,
		"maxQueryRowsAlert":         req.MaxQueryRowsAlert,
	})
	writeJSON(w, http.StatusOK, map[string]any{
		"policy":    req.SecurityPolicy,
		"currentIp": reqIP,
	})
}

func (s *Server) recordExfiltrationCheck(ctx context.Context, p *rbac.Principal, asset db.Asset, action string, rowCount int64, ipStr string) {
	if p == nil {
		return
	}
	pol := s.loadSecurityPolicy(ctx)
	nowMs := time.Now().UnixMilli()
	cutoffMs := nowMs - 3600_000

	var exportCount int
	if action == "export" {
		s.exfilMu.Lock()
		if s.exfilBuckets == nil {
			s.exfilBuckets = make(map[string][]int64)
		}
		hist := s.exfilBuckets[p.User.ID]
		pruned := make([]int64, 0, len(hist)+1)
		for _, ts := range hist {
			if ts >= cutoffMs {
				pruned = append(pruned, ts)
			}
		}
		pruned = append(pruned, nowMs)
		s.exfilBuckets[p.User.ID] = pruned
		exportCount = len(pruned)
		s.exfilMu.Unlock()
	}

	highRows := rowCount >= int64(pol.MaxQueryRowsAlert)
	highExportFreq := action == "export" && exportCount > pol.ExportRateLimitPerHour
	if !highRows && !highExportFreq {
		return
	}

	reason := fmt.Sprintf("单次返回/请求行数达到 %d 行（预警阈值 %d）", rowCount, pol.MaxQueryRowsAlert)
	if highExportFreq {
		reason = fmt.Sprintf("近 1 小时连续导出 %d 次（预警阈值 %d 次/小时）", exportCount, pol.ExportRateLimitPerHour)
	}
	_ = s.audit.Record(ctx, p.User.ID, p.User.Username, asset.ID, asset.EnvTier, "security", "exfiltration_risk_alert", "high", ipStr, map[string]any{
		"triggerAction": action,
		"rowCount":      rowCount,
		"exportCount":   exportCount,
		"reason":        reason,
	})

	if pol.NotifyChannelID != "" {
		if ch, err := s.store.GetNotificationChannel(ctx, pol.NotifyChannelID); err == nil && ch.ID != "" {
			go func() {
				nCtx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
				defer cancel()
				_ = notify.SendToChannel(nCtx, s.store, ch, notify.EventPayload{
					EventKind: "security.exfiltration_alert",
					RefID:     asset.ID,
					Title:     fmt.Sprintf("防拖库风控告警：%s (%s)", p.User.Username, asset.AssetName),
					Summary:   reason,
					Severity:  "critical",
					Fields: []notify.EventField{
						{Label: "操作用户", Value: p.User.Username},
						{Label: "来源 IP", Value: ipStr},
						{Label: "目标资产", Value: asset.AssetName},
					},
				})
			}()
		}
	}
}

// ---------------- Row & Column Access Control (RLS / CLS) ----------------

func (s *Server) handleListDataAccessPolicies(w http.ResponseWriter, r *http.Request) {
	items, err := s.store.ListDataAccessPolicies(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleSaveDataAccessPolicy(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req db.DataAccessPolicy
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.Name) == "" || strings.TrimSpace(req.SubjectID) == "" {
		writeError(w, http.StatusBadRequest, "missing_fields", "策略名称与授权主体不能为空")
		return
	}
	req.CreatedBy = p.User.Username
	saved, err := s.store.UpsertDataAccessPolicy(r.Context(), req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, saved.AssetID, "", "rbac", "save_data_access_policy", "high", clientIP(r), map[string]any{
		"policyId":      saved.ID,
		"name":          saved.Name,
		"subjectType":   saved.SubjectType,
		"subjectId":     saved.SubjectID,
		"deniedColumns": saved.DeniedColumns,
	})
	writeJSON(w, http.StatusOK, map[string]any{"item": saved})
}

func (s *Server) handleDeleteDataAccessPolicy(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	id := r.PathValue("policyId")
	if err := s.store.DeleteDataAccessPolicy(r.Context(), id); err != nil {
		writeError(w, http.StatusInternalServerError, "delete_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "rbac", "delete_data_access_policy", "high", clientIP(r), map[string]any{"policyId": id})
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true})
}

func escapePolicySQLValue(v string) string {
	return strings.ReplaceAll(v, "'", "''")
}

func expandRLSTemplate(expr string, p *rbac.Principal) string {
	repl := strings.NewReplacer(
		"{{username}}", escapePolicySQLValue(p.User.Username),
		"{{userId}}", escapePolicySQLValue(p.User.ID),
		"{{email}}", escapePolicySQLValue(p.User.Email),
	)
	return strings.TrimSpace(repl.Replace(expr))
}

func (s *Server) resolveUserDataPolicies(
	ctx context.Context,
	p *rbac.Principal,
	assetID, database, schema, table string,
) (deniedCols map[string]struct{}, rowFilters []string, policyNames []string) {
	deniedCols = make(map[string]struct{})
	if p == nil || p.IsSuperAdmin {
		return deniedCols, nil, nil
	}
	policies, err := s.store.ListMatchingDataAccessPolicies(ctx, assetID, database, schema, table)
	if err != nil || len(policies) == 0 {
		return deniedCols, nil, nil
	}

	roleMatches := make(map[string]bool)
	for _, r := range p.Roles {
		roleMatches[strings.ToLower(r.ID)] = true
		roleMatches[strings.ToLower(r.RoleCode)] = true
	}

	for _, pol := range policies {
		subjType := strings.ToLower(strings.TrimSpace(pol.SubjectType))
		subjID := strings.ToLower(strings.TrimSpace(pol.SubjectID))
		matched := false
		switch subjType {
		case "user":
			matched = subjID == strings.ToLower(p.User.ID) || subjID == strings.ToLower(p.User.Username)
		default: // role
			matched = roleMatches[subjID]
		}
		if !matched {
			continue
		}
		policyNames = append(policyNames, pol.Name)
		for _, col := range pol.DeniedColumns {
			if c := strings.ToLower(strings.TrimSpace(col)); c != "" {
				deniedCols[c] = struct{}{}
			}
		}
		if f := expandRLSTemplate(pol.RowFilterExpr, p); f != "" {
			rowFilters = append(rowFilters, f)
		}
	}
	return deniedCols, rowFilters, policyNames
}

func applyColumnAccessMask(cols []string, rows [][]any, deniedCols map[string]struct{}) int {
	if len(deniedCols) == 0 || len(cols) == 0 || len(rows) == 0 {
		return 0
	}
	var denyIdx []int
	for i, c := range cols {
		low := strings.ToLower(strings.TrimSpace(c))
		if dot := strings.LastIndexByte(low, '.'); dot >= 0 {
			low = low[dot+1:]
		}
		if _, ok := deniedCols[low]; ok {
			denyIdx = append(denyIdx, i)
		}
	}
	if len(denyIdx) == 0 {
		return 0
	}
	masked := 0
	for r := range rows {
		for _, ci := range denyIdx {
			if ci < len(rows[r]) && rows[r][ci] != nil {
				rows[r][ci] = "[DENIED: 无列访问权限]"
				masked++
			}
		}
	}
	return masked
}

// ---------------- Compliance Report & Watermark Trace ----------------

type complianceReportStat struct {
	Key   string `json:"key"`
	Count int    `json:"count"`
}

func (s *Server) handleComplianceReport(w http.ResponseWriter, r *http.Request) {
	nowMs := time.Now().UnixMilli()
	fromMs := nowMs - 7*24*3600*1000
	toMs := nowMs
	if raw := strings.TrimSpace(r.URL.Query().Get("startMs")); raw != "" {
		if v, err := strconv.ParseInt(raw, 10, 64); err == nil && v > 0 {
			fromMs = v
		}
	}
	if raw := strings.TrimSpace(r.URL.Query().Get("endMs")); raw != "" {
		if v, err := strconv.ParseInt(raw, 10, 64); err == nil && v > 0 {
			toMs = v
		}
	}
	format := strings.ToLower(strings.TrimSpace(firstString(r.URL.Query().Get("format"), "json")))

	logs, err := s.store.ListAuditLogs(r.Context(), db.AuditFilter{
		FromMs: fromMs,
		ToMs:   toMs,
		Limit:  500,
	})
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}

	byOp := map[string]int{}
	byRisk := map[string]int{}
	byUser := map[string]int{}
	var highRiskEvents []db.AuditLog
	var failedLogins, highRiskCount, ticketOps, queryOps, sshOps int
	for _, lg := range logs {
		byOp[lg.OpKind]++
		byRisk[lg.RiskLevel]++
		byUser[firstString(lg.Username, "-")]++
		if lg.RiskLevel == "high" || lg.RiskLevel == "critical" {
			highRiskCount++
			if len(highRiskEvents) < 50 {
				highRiskEvents = append(highRiskEvents, lg)
			}
		}
		if lg.OpAction == "login_failed" || lg.OpAction == "ip_allowlist_blocked" {
			failedLogins++
		}
		switch lg.OpKind {
		case "ticket":
			ticketOps++
		case "query", "export":
			queryOps++
		case "ssh_cmd", "sftp":
			sshOps++
		}
	}

	toSorted := func(m map[string]int) []complianceReportStat {
		out := make([]complianceReportStat, 0, len(m))
		for k, v := range m {
			out = append(out, complianceReportStat{Key: k, Count: v})
		}
		sort.Slice(out, func(i, j int) bool {
			if out[i].Count != out[j].Count {
				return out[i].Count > out[j].Count
			}
			return out[i].Key < out[j].Key
		})
		return out
	}

	switch format {
	case "csv":
		w.Header().Set("Content-Type", "text/csv; charset=utf-8")
		w.Header().Set("Content-Disposition", `attachment; filename="quesail-compliance-report.csv"`)
		_, _ = w.Write([]byte("\xEF\xBB\xBF")) // UTF-8 BOM for Excel
		cw := csv.NewWriter(w)
		_ = cw.Write([]string{"时间", "用户名", "操作类别", "动作", "风险等级", "来源IP", "环境", "详情"})
		for _, lg := range logs {
			_ = cw.Write([]string{
				time.UnixMilli(lg.CreatedMs).Format("2006-01-02 15:04:05"),
				lg.Username,
				lg.OpKind,
				lg.OpAction,
				lg.RiskLevel,
				lg.ClientIP,
				lg.EnvTier,
				string(lg.DetailJSON),
			})
		}
		cw.Flush()
		return

	case "markdown", "md":
		w.Header().Set("Content-Type", "text/markdown; charset=utf-8")
		w.Header().Set("Content-Disposition", `attachment; filename="quesail-compliance-report.md"`)
		var b strings.Builder
		fmt.Fprintf(&b, "# Quesail 安全合规审计报告\n\n")
		fmt.Fprintf(&b, "- 统计区间：%s ~ %s\n", time.UnixMilli(fromMs).Format("2006-01-02 15:04"), time.UnixMilli(toMs).Format("2006-01-02 15:04"))
		fmt.Fprintf(&b, "- 审计事件总数：%d\n- 高危/严重事件：%d\n- 失败登录/拦截：%d\n- 工单变更操作：%d\n- 查询与导出：%d\n- SSH/SFTP 运维：%d\n\n",
			len(logs), highRiskCount, failedLogins, ticketOps, queryOps, sshOps)
		fmt.Fprintf(&b, "## 高危审计明细\n\n| 时间 | 用户 | 类别 | 动作 | 风险 | IP |\n| --- | --- | --- | --- | --- | --- |\n")
		for _, lg := range highRiskEvents {
			fmt.Fprintf(&b, "| %s | %s | %s | %s | %s | %s |\n",
				time.UnixMilli(lg.CreatedMs).Format("2006-01-02 15:04:05"),
				lg.Username, lg.OpKind, lg.OpAction, lg.RiskLevel, firstString(lg.ClientIP, "-"))
		}
		_, _ = w.Write([]byte(b.String()))
		return

	default:
		writeJSON(w, http.StatusOK, map[string]any{
			"fromMs":         fromMs,
			"toMs":           toMs,
			"totalEvents":    len(logs),
			"highRiskCount":  highRiskCount,
			"failedLogins":   failedLogins,
			"ticketOps":      ticketOps,
			"queryOps":       queryOps,
			"sshOps":         sshOps,
			"byOpKind":       toSorted(byOp),
			"byRiskLevel":    toSorted(byRisk),
			"topUsers":       toSorted(byUser),
			"highRiskEvents": highRiskEvents,
		})
	}
}

var (
	wmIPv4Re = regexp.MustCompile(`\b(?:\d{1,3}\.){3}\d{1,3}\b`)
	wmDateRe = regexp.MustCompile(`\b\d{4}[-/]\d{1,2}[-/]\d{1,2}(?:[ T]\d{1,2}:\d{2}(?::\d{2})?)?\b`)
)

func (s *Server) handleWatermarkTrace(w http.ResponseWriter, r *http.Request) {
	q := strings.TrimSpace(r.URL.Query().Get("q"))
	windowMin := 60
	if raw := strings.TrimSpace(r.URL.Query().Get("windowMinutes")); raw != "" {
		if v, err := strconv.Atoi(raw); err == nil && v > 0 && v <= 10080 {
			windowMin = v
		}
	}

	ips := wmIPv4Re.FindAllString(q, 5)
	dates := wmDateRe.FindAllString(q, 5)

	// Extract non-empty text tokens ignoring separators like ·, |, /, commas
	cleanQ := wmIPv4Re.ReplaceAllString(q, " ")
	cleanQ = wmDateRe.ReplaceAllString(cleanQ, " ")
	rawTokens := strings.FieldsFunc(cleanQ, func(ch rune) bool {
		return ch == ' ' || ch == '·' || ch == '|' || ch == ',' || ch == ';' || ch == '\t'
	})
	var candidateUser string
	var tokens []string
	for _, tk := range rawTokens {
		tk = strings.TrimSpace(tk)
		if tk == "" || len([]rune(tk)) < 2 {
			continue
		}
		tokens = append(tokens, tk)
		if candidateUser == "" {
			candidateUser = tk
		}
	}

	var fromMs, toMs int64
	if len(dates) > 0 {
		for _, layout := range []string{"2006-01-02 15:04:05", "2006-01-02T15:04:05", "2006-01-02 15:04", "2006-01-02"} {
			if tParsed, err := time.ParseInLocation(layout, dates[0], time.Local); err == nil {
				halfWin := int64(windowMin) * 60 * 1000
				fromMs = tParsed.UnixMilli() - halfWin
				toMs = tParsed.UnixMilli() + halfWin
				break
			}
		}
	}

	var matchedUsers []db.User
	if candidateUser != "" {
		if users, err := s.store.ListUsers(r.Context(), candidateUser, nil, 20, 0); err == nil {
			matchedUsers = users
		}
	}

	filter := db.AuditFilter{
		FromMs: fromMs,
		ToMs:   toMs,
		Limit:  100,
	}
	if len(matchedUsers) == 1 {
		filter.Username = matchedUsers[0].Username
	} else if len(ips) > 0 {
		filter.ClientIP = ips[0]
	} else if candidateUser != "" {
		filter.Username = candidateUser
	}

	events, err := s.store.ListAuditLogs(r.Context(), filter)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "trace_failed", err.Error())
		return
	}

	summary := fmt.Sprintf("共提取 IP=%v、时间标记=%v、用户线索=%v；关联命中 %d 名用户及 %d 条审计行为轨迹。",
		ips, dates, tokens, len(matchedUsers), len(events))
	writeJSON(w, http.StatusOK, map[string]any{
		"query": q,
		"parsedTokens": map[string]any{
			"ips":   ips,
			"dates": dates,
			"terms": tokens,
		},
		"matchedUsers": matchedUsers,
		"events":       events,
		"summary":      summary,
	})
}
