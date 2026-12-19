package httpapi

import (
	"context"
	"encoding/json"
	"net/http"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

const biDashboardsSettingKey = "bi_dashboards_v1"

// BIDashboardCard defines one widget card inside a multi-card BI dashboard.
type BIDashboardCard struct {
	ID        string `json:"id"`
	Title     string `json:"title"`
	Span      int    `json:"span"` // 6 | 12 | 24
	ChartKind string `json:"chartKind"` // kpi | bar | line | area | pie | table
	SQLText   string `json:"sqlText"`
	ReportID  string `json:"reportId,omitempty"`
}

// BIDashboard groups multiple BI cards with layout and auto-refresh settings.
type BIDashboard struct {
	ID          string            `json:"id"`
	Title       string            `json:"title"`
	Description string            `json:"description,omitempty"`
	AssetID     string            `json:"assetId,omitempty"`
	Database    string            `json:"database,omitempty"`
	RefreshSec  int               `json:"refreshSec"`
	Shared      bool              `json:"shared"`
	Cards       []BIDashboardCard `json:"cards"`
	OwnerID     string            `json:"ownerId"`
	UpdatedMs   int64             `json:"updatedMs"`
}

func (s *Server) registerBiDashboardRoutes(mux *http.ServeMux) {
	mux.HandleFunc("GET /api/v1/bi/dashboards", s.rbac.Middleware("query:read", s.handleListBIDashboards))
	mux.HandleFunc("POST /api/v1/bi/dashboards", s.rbac.Middleware("query:read", s.handleSaveBIDashboard))
	mux.HandleFunc("DELETE /api/v1/bi/dashboards/{id}", s.rbac.Middleware("query:read", s.handleDeleteBIDashboard))
	mux.HandleFunc("POST /api/v1/bi/dashboards/generate", s.rbac.Middleware("query:read", s.handleGenerateBIDashboard))
}

func (s *Server) loadBIDashboards(ctx context.Context) []BIDashboard {
	if s.store == nil {
		return []BIDashboard{}
	}
	raw, err := s.store.GetSetting(ctx, biDashboardsSettingKey)
	if err != nil || strings.TrimSpace(raw) == "" {
		return []BIDashboard{}
	}
	var out []BIDashboard
	if err := json.Unmarshal([]byte(raw), &out); err != nil {
		return []BIDashboard{}
	}
	return out
}

func (s *Server) saveBIDashboards(ctx context.Context, list []BIDashboard) error {
	raw, err := json.Marshal(list)
	if err != nil {
		return err
	}
	return s.store.SetSetting(ctx, biDashboardsSettingKey, string(raw))
}

func (s *Server) handleListBIDashboards(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	all := s.loadBIDashboards(r.Context())
	out := make([]BIDashboard, 0, len(all))
	for _, d := range all {
		if d.Shared || (p != nil && (p.IsSuperAdmin || d.OwnerID == p.User.ID)) {
			out = append(out, d)
		}
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": out})
}

func (s *Server) handleSaveBIDashboard(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req BIDashboard
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	req.Title = strings.TrimSpace(req.Title)
	if req.Title == "" {
		writeError(w, http.StatusBadRequest, "bad_request", "仪表盘标题不能为空")
		return
	}
	for i := range req.Cards {
		if req.Cards[i].ID == "" {
			req.Cards[i].ID = db.NewUUIDv7()
		}
		if req.Cards[i].Span != 6 && req.Cards[i].Span != 12 && req.Cards[i].Span != 24 {
			req.Cards[i].Span = 12
		}
	}
	all := s.loadBIDashboards(r.Context())
	req.UpdatedMs = time.Now().UnixMilli()
	updated := false
	for i := range all {
		if req.ID != "" && all[i].ID == req.ID {
			req.OwnerID = all[i].OwnerID
			all[i] = req
			updated = true
			break
		}
	}
	if !updated {
		req.ID = db.NewUUIDv7()
		if p != nil {
			req.OwnerID = p.User.ID
		}
		all = append([]BIDashboard{req}, all...)
	}
	if err := s.saveBIDashboards(r.Context(), all); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"item": req})
}

func (s *Server) handleDeleteBIDashboard(w http.ResponseWriter, r *http.Request) {
	id := strings.TrimSpace(r.PathValue("id"))
	all := s.loadBIDashboards(r.Context())
	next := make([]BIDashboard, 0, len(all))
	for _, d := range all {
		if d.ID != id {
			next = append(next, d)
		}
	}
	if err := s.saveBIDashboards(r.Context(), next); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true})
}

func (s *Server) handleGenerateBIDashboard(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Prompt   string `json:"prompt"`
		AssetID  string `json:"assetId"`
		Database string `json:"database"`
		Table    string `json:"table"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	tbl := firstString(strings.TrimSpace(req.Table), "orders")
	prompt := firstString(strings.TrimSpace(req.Prompt), "业务核心指标总览")
	dash := BIDashboard{
		ID:          db.NewUUIDv7(),
		Title:       prompt,
		Description: "由 Text-to-Dashboard 模板自动生成的 4 卡片分析看板（可按真实表字段微调 SQL）",
		AssetID:     req.AssetID,
		Database:    req.Database,
		RefreshSec:  60,
		Shared:      true,
		Cards: []BIDashboardCard{
			{ID: db.NewUUIDv7(), Title: "核心总量 KPI", Span: 6, ChartKind: "kpi", SQLText: "SELECT COUNT(*) AS total_cnt FROM " + tbl + ";"},
			{ID: db.NewUUIDv7(), Title: "状态分布占比", Span: 6, ChartKind: "pie", SQLText: "SELECT status, COUNT(*) AS cnt FROM " + tbl + " GROUP BY status;"},
			{ID: db.NewUUIDv7(), Title: "近 30 天趋势", Span: 12, ChartKind: "line", SQLText: "SELECT DATE(created_at) AS dt, COUNT(*) AS cnt FROM " + tbl + " GROUP BY DATE(created_at) ORDER BY dt DESC LIMIT 30;"},
			{ID: db.NewUUIDv7(), Title: "明细 Top 20", Span: 24, ChartKind: "table", SQLText: "SELECT * FROM " + tbl + " LIMIT 20;"},
		},
		UpdatedMs: time.Now().UnixMilli(),
	}
	writeJSON(w, http.StatusOK, map[string]any{"item": dash, "mode": "template_ready"})
}
