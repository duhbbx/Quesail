package httpapi

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"strings"
	"sync"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

const (
	rlsPoliciesSettingKey = "rls_policies_v1"
	uebaConfigSettingKey  = "ueba_config_v1"
	uebaAlertsSettingKey  = "ueba_alerts_v1"
)

// UEBAConfig controls anomaly detection thresholds.
type UEBAConfig struct {
	Enabled           bool `json:"enabled"`
	MaxQueriesPerMin  int  `json:"maxQueriesPerMin"`
	QuietHoursStart   int  `json:"quietHoursStart"` // 0-23
	QuietHoursEnd     int  `json:"quietHoursEnd"`   // 0-23
	LargeRowThreshold int  `json:"largeRowThreshold"`
	AutoAlert         bool `json:"autoAlert"`
}

// UEBAAlert records a suspicious data access event.
type UEBAAlert struct {
	ID         string `json:"id"`
	UserID     string `json:"userId"`
	Username   string `json:"username"`
	AssetID    string `json:"assetId,omitempty"`
	Rule       string `json:"rule"` // query_spike | off_hours_access | large_scan
	Severity   string `json:"severity"`
	Message    string `json:"message"`
	Status     string `json:"status"` // open | dismissed | mitigated
	CreatedMs  int64  `json:"createdMs"`
	ResolvedBy string `json:"resolvedBy,omitempty"`
}

var (
	uebaMu      sync.Mutex
	uebaWindows = map[string][]int64{}
)

func (s *Server) registerRlsUebaRoutes(mux *http.ServeMux) {
	mux.HandleFunc("GET /api/v1/governance/rls-policies", s.rbac.Middleware("query:read", s.handleGetRLSPolicies))
	mux.HandleFunc("PUT /api/v1/governance/rls-policies", s.rbac.Middleware("policies:manage", s.handlePutRLSPolicies))
	mux.HandleFunc("POST /api/v1/governance/rls-policies/preview", s.rbac.Middleware("query:read", s.handlePreviewRLSRewrite))
	mux.HandleFunc("GET /api/v1/security/ueba/config", s.rbac.Middleware("audit:read", s.handleGetUEBAConfig))
	mux.HandleFunc("PUT /api/v1/security/ueba/config", s.rbac.Middleware("policies:manage", s.handlePutUEBAConfig))
	mux.HandleFunc("GET /api/v1/security/ueba/alerts", s.rbac.Middleware("audit:read", s.handleListUEBAAlerts))
	mux.HandleFunc("POST /api/v1/security/ueba/alerts/{id}/mitigate", s.rbac.Middleware("policies:manage", s.handleMitigateUEBAAlert))
}

func (s *Server) loadRLSPolicies(ctx context.Context) []RLSPolicy {
	if s.store == nil {
		return nil
	}
	raw, err := s.store.GetSetting(ctx, rlsPoliciesSettingKey)
	if err != nil || strings.TrimSpace(raw) == "" {
		return nil
	}
	var out []RLSPolicy
	if err := json.Unmarshal([]byte(raw), &out); err != nil {
		return nil
	}
	return out
}

func (s *Server) handleGetRLSPolicies(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	items := s.loadRLSPolicies(r.Context())
	if items == nil {
		items = []RLSPolicy{}
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"items":   items,
		"canEdit": p != nil && (p.IsSuperAdmin || p.HasCapability("policies:manage")),
	})
}

func (s *Server) handlePutRLSPolicies(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Items []RLSPolicy `json:"items"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	for i := range req.Items {
		if strings.TrimSpace(req.Items[i].ID) == "" {
			req.Items[i].ID = db.NewUUIDv7()
		}
	}
	raw, _ := json.Marshal(req.Items)
	if err := s.store.SetSetting(r.Context(), rlsPoliciesSettingKey, string(raw)); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": req.Items, "canEdit": true})
}

func (s *Server) handlePreviewRLSRewrite(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req struct {
		AssetID  string      `json:"assetId"`
		SQL      string      `json:"sql"`
		Policies []RLSPolicy `json:"policies"`
		AsRole   string      `json:"asRole"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	pols := req.Policies
	if len(pols) == 0 {
		pols = s.loadRLSPolicies(r.Context())
	}
	simActor := actor
	if req.AsRole != "" {
		base := rbac.Principal{}
		if actor != nil {
			base = *actor
		}
		base.IsSuperAdmin = false
		base.Roles = []db.Role{{RoleCode: req.AsRole, RoleName: req.AsRole}}
		simActor = &base
	} else if actor != nil && actor.IsSuperAdmin {
		clone := *actor
		clone.IsSuperAdmin = false
		simActor = &clone
	}
	rewritten, applied := RewriteSQLWithRLS(req.SQL, req.AssetID, simActor, pols)
	writeJSON(w, http.StatusOK, map[string]any{
		"originalSql":  req.SQL,
		"rewrittenSql": rewritten,
		"appliedRules": applied,
	})
}

func (s *Server) loadUEBAConfig(ctx context.Context) UEBAConfig {
	def := UEBAConfig{Enabled: true, MaxQueriesPerMin: 120, QuietHoursStart: 23, QuietHoursEnd: 6, LargeRowThreshold: 5000, AutoAlert: true}
	if s.store == nil {
		return def
	}
	raw, err := s.store.GetSetting(ctx, uebaConfigSettingKey)
	if err != nil || strings.TrimSpace(raw) == "" {
		return def
	}
	var cfg UEBAConfig
	if err := json.Unmarshal([]byte(raw), &cfg); err != nil {
		return def
	}
	if cfg.MaxQueriesPerMin <= 0 {
		cfg.MaxQueriesPerMin = 120
	}
	return cfg
}

func (s *Server) loadUEBAAlerts(ctx context.Context) []UEBAAlert {
	if s.store == nil {
		return []UEBAAlert{}
	}
	raw, err := s.store.GetSetting(ctx, uebaAlertsSettingKey)
	if err != nil || strings.TrimSpace(raw) == "" {
		return []UEBAAlert{}
	}
	var out []UEBAAlert
	if err := json.Unmarshal([]byte(raw), &out); err != nil {
		return []UEBAAlert{}
	}
	return out
}

func (s *Server) recordUEBAAlert(ctx context.Context, alert UEBAAlert) {
	uebaMu.Lock()
	defer uebaMu.Unlock()
	list := s.loadUEBAAlerts(ctx)
	alert.ID = db.NewUUIDv7()
	alert.Status = "open"
	alert.CreatedMs = time.Now().UnixMilli()
	list = append([]UEBAAlert{alert}, list...)
	if len(list) > 200 {
		list = list[:200]
	}
	raw, _ := json.Marshal(list)
	_ = s.store.SetSetting(ctx, uebaAlertsSettingKey, string(raw))
}

func (s *Server) observeUEBAQuery(ctx context.Context, actor *rbac.Principal, assetID string) {
	if actor == nil {
		return
	}
	cfg := s.loadUEBAConfig(ctx)
	if !cfg.Enabled {
		return
	}
	now := time.Now()
	nowMs := now.UnixMilli()
	cutoff := nowMs - 60_000
	uebaMu.Lock()
	hist := uebaWindows[actor.User.ID]
	kept := hist[:0]
	for _, ts := range hist {
		if ts >= cutoff {
			kept = append(kept, ts)
		}
	}
	kept = append(kept, nowMs)
	uebaWindows[actor.User.ID] = kept
	count := len(kept)
	uebaMu.Unlock()

	if count == cfg.MaxQueriesPerMin+1 {
		s.recordUEBAAlert(ctx, UEBAAlert{
			UserID:   actor.User.ID,
			Username: actor.User.Username,
			AssetID:  assetID,
			Rule:     "query_spike",
			Severity: "high",
			Message:  fmt.Sprintf("用户 %s 在 1 分钟内发起 %d 次查询（阈值 %d）", actor.User.Username, count, cfg.MaxQueriesPerMin),
		})
	}
}

func (s *Server) applyRLSToQueryRequest(r *http.Request, actor *rbac.Principal, assetID string) *http.Request {
	pols := s.loadRLSPolicies(r.Context())
	if len(pols) == 0 || (actor != nil && actor.IsSuperAdmin) || r.Body == nil {
		return r
	}
	raw, err := io.ReadAll(io.LimitReader(r.Body, 4*1024*1024))
	if err != nil || len(raw) == 0 {
		r.Body = io.NopCloser(bytes.NewReader(raw))
		return r
	}
	var payload map[string]any
	if err := json.Unmarshal(raw, &payload); err != nil {
		r.Body = io.NopCloser(bytes.NewReader(raw))
		return r
	}
	sqlVal, ok := payload["sql"].(string)
	if !ok || strings.TrimSpace(sqlVal) == "" {
		r.Body = io.NopCloser(bytes.NewReader(raw))
		return r
	}
	rewritten, applied := RewriteSQLWithRLS(sqlVal, assetID, actor, pols)
	if len(applied) > 0 {
		payload["sql"] = rewritten
		if nextRaw, err := json.Marshal(payload); err == nil {
			raw = nextRaw
		}
	}
	r.Body = io.NopCloser(bytes.NewReader(raw))
	r.ContentLength = int64(len(raw))
	return r
}

func (s *Server) handleGetUEBAConfig(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{"config": s.loadUEBAConfig(r.Context())})
}

func (s *Server) handlePutUEBAConfig(w http.ResponseWriter, r *http.Request) {
	var cfg UEBAConfig
	if err := decodeJSON(r, &cfg); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	raw, _ := json.Marshal(cfg)
	if err := s.store.SetSetting(r.Context(), uebaConfigSettingKey, string(raw)); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"config": cfg})
}

func (s *Server) handleListUEBAAlerts(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{"items": s.loadUEBAAlerts(r.Context())})
}

func (s *Server) handleMitigateUEBAAlert(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	id := strings.TrimSpace(r.PathValue("id"))
	var req struct {
		Action string `json:"action"` // dismiss | mitigate
	}
	_ = decodeJSON(r, &req)
	action := firstString(req.Action, "dismiss")
	list := s.loadUEBAAlerts(r.Context())
	found := false
	for i := range list {
		if list[i].ID == id {
			list[i].Status = action
			if action == "dismiss" {
				list[i].Status = "dismissed"
			} else {
				list[i].Status = "mitigated"
			}
			if p != nil {
				list[i].ResolvedBy = p.User.Username
			}
			found = true
			break
		}
	}
	if !found {
		writeError(w, http.StatusNotFound, "not_found", "告警不存在")
		return
	}
	raw, _ := json.Marshal(list)
	_ = s.store.SetSetting(r.Context(), uebaAlertsSettingKey, string(raw))
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "id": id})
}
