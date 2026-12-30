package httpapi

import (
	"context"
	"encoding/json"
	"io"
	"net/http"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/sqllint"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

const sqlLintRulesSettingKey = "sql_lint_rules_v1"

func (s *Server) loadSQLLintRules(ctx context.Context) []sqllint.RuleConfig {
	if s.store == nil {
		return sqllint.DefaultRules()
	}
	raw, err := s.store.GetSetting(ctx, sqlLintRulesSettingKey)
	if err != nil || strings.TrimSpace(raw) == "" {
		return sqllint.DefaultRules()
	}
	var custom []sqllint.RuleConfig
	if err := json.Unmarshal([]byte(raw), &custom); err != nil {
		return sqllint.DefaultRules()
	}
	return sqllint.MergeWithDefaults(custom)
}

func (s *Server) evaluateSQLLint(ctx context.Context, sqlText, envTier string) []sqllint.Violation {
	if strings.TrimSpace(sqlText) == "" {
		return nil
	}
	rules := s.loadSQLLintRules(ctx)
	violations := sqllint.Evaluate(sqlText, envTier, rules)
	v16 := s.evaluateV16PatternAndDeepLint(ctx, sqlText, "", envTier)
	if len(v16) == 0 {
		return violations
	}
	seen := make(map[string]struct{}, len(violations))
	for _, v := range violations {
		seen[v.RuleID+"|"+v.Message] = struct{}{}
	}
	for _, v := range v16 {
		key := v.RuleID + "|" + v.Message
		if _, dup := seen[key]; dup {
			continue
		}
		seen[key] = struct{}{}
		violations = append(violations, v)
	}
	return violations
}

func (s *Server) sqllintDiagnostics(ctx context.Context, sqlText, envTier string) []worker.SQLDiagnostic {
	violations := s.evaluateSQLLint(ctx, sqlText, envTier)
	if len(violations) == 0 {
		return nil
	}
	out := make([]worker.SQLDiagnostic, 0, len(violations))
	for _, v := range violations {
		out = append(out, worker.SQLDiagnostic{
			Severity:  v.Severity,
			Line:      v.Line,
			Column:    v.Column,
			EndLine:   v.EndLine,
			EndColumn: v.EndColumn,
			Message:   "[规范] " + v.RuleName + "：" + v.Message,
			Code:      "LINT_" + strings.ToUpper(v.RuleID),
		})
	}
	return out
}

func appendSQLLintToPolicyCheck(polRes *worker.PolicyCheckResult, violations []sqllint.Violation) {
	if polRes == nil || len(violations) == 0 {
		return
	}
	hasBlock := false
	warnCount := 0
	blockCount := 0
	for _, v := range violations {
		action := "warn"
		if v.Action == "block" {
			action = "block"
			hasBlock = true
			blockCount++
		} else {
			warnCount++
		}
		polRes.Violations = append(polRes.Violations, worker.PolicyViolation{
			StatementIndex:   v.StatementIndex,
			Line:             v.Line,
			RuleID:           v.RuleID,
			StatementPreview: v.StatementPreview,
			Reason:           v.RuleName + "：" + v.Message,
			Action:           action,
		})
	}
	if hasBlock {
		polRes.Allowed = false
		polRes.EffectiveAction = "block"
	} else if strings.TrimSpace(polRes.EffectiveAction) == "" || polRes.EffectiveAction == "allow" {
		polRes.EffectiveAction = "warn"
	}
	if strings.TrimSpace(polRes.Summary) == "" {
		polRes.Summary = "已完成策略与 SQL 规范规则检查"
	}
	if blockCount > 0 || warnCount > 0 {
		polRes.Summary = polRes.Summary + "（SQL 规范命中: 拦截 " + itoaSimple(blockCount) + " 条 / 告警 " + itoaSimple(warnCount) + " 条）"
	}
}

func itoaSimple(n int) string {
	if n == 0 {
		return "0"
	}
	sign := ""
	if n < 0 {
		sign = "-"
		n = -n
	}
	var digits [20]byte
	i := len(digits)
	for n > 0 {
		i--
		digits[i] = byte('0' + n%10)
		n /= 10
	}
	return sign + string(digits[i:])
}

func (s *Server) handleGetSQLLintRules(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	rules := s.loadSQLLintRules(r.Context())
	canEdit := p != nil && (p.IsSuperAdmin || p.HasCapability("policies:manage"))
	writeJSON(w, http.StatusOK, map[string]any{
		"rules":     rules,
		"canEdit":   canEdit,
		"updatedMs": time.Now().UnixMilli(),
	})
}

func (s *Server) handleSaveSQLLintRules(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	raw, err := io.ReadAll(io.LimitReader(r.Body, 256*1024))
	if err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	var wrapper struct {
		Rules []sqllint.RuleConfig `json:"rules"`
	}
	var incoming []sqllint.RuleConfig
	if err := json.Unmarshal(raw, &wrapper); err == nil && len(wrapper.Rules) > 0 {
		incoming = wrapper.Rules
	} else if err := json.Unmarshal(raw, &incoming); err != nil {
		writeError(w, http.StatusBadRequest, "invalid_sql_lint_rules", err.Error())
		return
	}
	merged := sqllint.MergeWithDefaults(incoming)
	encoded, err := json.Marshal(merged)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "encode_failed", err.Error())
		return
	}
	if err := s.store.SetSetting(r.Context(), sqlLintRulesSettingKey, string(encoded)); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	if s.audit != nil && p != nil {
		_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "settings", "update_sql_lint_rules", "medium", clientIP(r), nil)
	}
	if s.events != nil {
		s.events.Broadcast("sql_lint_rules.updated", map[string]any{"rules": merged})
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"rules":     merged,
		"canEdit":   true,
		"updatedMs": time.Now().UnixMilli(),
	})
}

func (s *Server) handleResetSQLLintRules(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	defaults := sqllint.DefaultRules()
	encoded, err := json.Marshal(defaults)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "encode_failed", err.Error())
		return
	}
	if err := s.store.SetSetting(r.Context(), sqlLintRulesSettingKey, string(encoded)); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	if s.audit != nil && p != nil {
		_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "settings", "reset_sql_lint_rules", "medium", clientIP(r), nil)
	}
	if s.events != nil {
		s.events.Broadcast("sql_lint_rules.updated", map[string]any{"rules": defaults})
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"rules":     defaults,
		"canEdit":   true,
		"updatedMs": time.Now().UnixMilli(),
	})
}

func (s *Server) handleTestSQLLintRules(w http.ResponseWriter, r *http.Request) {
	var req struct {
		SQL     string               `json:"sql"`
		EnvTier string               `json:"envTier"`
		Rules   []sqllint.RuleConfig `json:"rules,omitempty"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	rules := s.loadSQLLintRules(r.Context())
	if len(req.Rules) > 0 {
		rules = sqllint.MergeWithDefaults(req.Rules)
	}
	violations := sqllint.Evaluate(req.SQL, firstString(req.EnvTier, "prod"), rules)
	if violations == nil {
		violations = []sqllint.Violation{}
	}
	errorCount := 0
	warningCount := 0
	for _, v := range violations {
		if v.Severity == "error" {
			errorCount++
		} else {
			warningCount++
		}
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"violations":   violations,
		"blocked":      errorCount > 0,
		"errorCount":   errorCount,
		"warningCount": warningCount,
	})
}
