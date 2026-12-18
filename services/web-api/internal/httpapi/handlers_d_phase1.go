package httpapi

import (
	"context"
	"encoding/json"
	"net/http"
	"strconv"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/audit"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

const siemForwarderConfigKey = "siem_forwarder_config"

func (s *Server) loadSIEMConfig(ctx context.Context) audit.SIEMConfig {
	cfg := audit.SIEMConfig{
		SyslogProtocol: "udp",
		SyslogFormat:   "rfc5424",
		MinRiskLevel:   "low",
		OpKinds:        []string{},
	}
	if s.store == nil {
		return cfg
	}
	raw, err := s.store.GetSetting(ctx, siemForwarderConfigKey)
	if err == nil && strings.TrimSpace(raw) != "" {
		_ = json.Unmarshal([]byte(raw), &cfg)
	}
	if cfg.SyslogProtocol == "" {
		cfg.SyslogProtocol = "udp"
	}
	if cfg.SyslogFormat == "" {
		cfg.SyslogFormat = "rfc5424"
	}
	if cfg.MinRiskLevel == "" {
		cfg.MinRiskLevel = "low"
	}
	if cfg.OpKinds == nil {
		cfg.OpKinds = []string{}
	}
	return cfg
}

func (s *Server) initSIEMForwarder(ctx context.Context) {
	if s == nil || s.audit == nil {
		return
	}
	cfg := s.loadSIEMConfig(ctx)
	fwd := audit.NewSIEMForwarder(cfg)
	s.siem = fwd
	s.audit.SetSIEMForwarder(fwd)
}

func maskSIEMConfig(cfg audit.SIEMConfig) map[string]any {
	tokenSet := strings.TrimSpace(cfg.WebhookToken) != ""
	return map[string]any{
		"enabled":         cfg.Enabled,
		"syslogEnabled":   cfg.SyslogEnabled,
		"syslogProtocol":  cfg.SyslogProtocol,
		"syslogAddr":      cfg.SyslogAddr,
		"syslogFormat":    cfg.SyslogFormat,
		"webhookEnabled":  cfg.WebhookEnabled,
		"webhookUrl":      cfg.WebhookURL,
		"webhookToken":    "",
		"webhookTokenSet": tokenSet,
		"minRiskLevel":    cfg.MinRiskLevel,
		"opKinds":         cfg.OpKinds,
	}
}

func (s *Server) handleVerifyAuditChain(w http.ResponseWriter, r *http.Request) {
	limit := 50000
	if raw := strings.TrimSpace(r.URL.Query().Get("limit")); raw != "" {
		if v, err := strconv.Atoi(raw); err == nil && v > 0 {
			limit = v
		}
	}
	rep, err := s.audit.VerifyChain(r.Context(), limit)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "verify_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, rep)
}

func (s *Server) handleGetSIEMConfig(w http.ResponseWriter, r *http.Request) {
	cfg := s.loadSIEMConfig(r.Context())
	var stats audit.SIEMStats
	if s.siem != nil {
		stats = s.siem.Stats()
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"config": maskSIEMConfig(cfg),
		"stats":  stats,
	})
}

func (s *Server) handleUpdateSIEMConfig(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	prev := s.loadSIEMConfig(r.Context())
	var req audit.SIEMConfig
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.WebhookToken) == "" {
		req.WebhookToken = prev.WebhookToken
	}
	if req.SyslogProtocol != "tcp" {
		req.SyslogProtocol = "udp"
	}
	if req.SyslogFormat != "cef" {
		req.SyslogFormat = "rfc5424"
	}
	if req.MinRiskLevel != "medium" && req.MinRiskLevel != "high" {
		req.MinRiskLevel = "low"
	}
	if req.OpKinds == nil {
		req.OpKinds = []string{}
	}
	raw, _ := json.Marshal(req)
	if err := s.store.SetSetting(r.Context(), siemForwarderConfigKey, string(raw)); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	if s.siem != nil {
		s.siem.UpdateConfig(req)
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "rbac", "update_siem_config", "high", clientIP(r), maskSIEMConfig(req))
	var stats audit.SIEMStats
	if s.siem != nil {
		stats = s.siem.Stats()
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"config": maskSIEMConfig(req),
		"stats":  stats,
	})
}

func (s *Server) handleTestSIEMForwarder(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	if s.siem == nil {
		writeError(w, http.StatusServiceUnavailable, "siem_unavailable", "SIEM 推送服务未初始化")
		return
	}
	sample := db.AuditLog{
		ID:         db.NewUUIDv7(),
		UserID:     actor.User.ID,
		Username:   actor.User.Username,
		EnvTier:    "prod",
		OpKind:     "security",
		OpAction:   "siem_connectivity_test",
		RiskLevel:  "high",
		ClientIP:   clientIP(r),
		DetailJSON: json.RawMessage(`{"message":"Quesail SIEM connectivity test event"}`),
		CreatedMs:  time.Now().UnixMilli(),
		ChainSeq:   1,
		PrevHash:   "GENESIS",
		RowHash:    "test-signature",
	}
	outcomes := s.siem.SendSync(r.Context(), sample)
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "rbac", "test_siem_forwarder", "low", clientIP(r), outcomes)
	writeJSON(w, http.StatusOK, map[string]any{
		"outcomes": outcomes,
		"stats":    s.siem.Stats(),
	})
}
