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

const sqlNotebooksSettingKey = "sql_notebooks_v1"

// NotebookCell represents one Markdown or SQL cell inside a SQL Notebook.
type NotebookCell struct {
	ID        string `json:"id"`
	Kind      string `json:"kind"` // markdown | sql
	Title     string `json:"title,omitempty"`
	Content   string `json:"content"`
	ChartKind string `json:"chartKind,omitempty"`
}

// SQLNotebook stores a collaborative multi-cell SQL analysis/runbook document.
type SQLNotebook struct {
	ID           string         `json:"id"`
	Title        string         `json:"title"`
	Description  string         `json:"description,omitempty"`
	AssetID      string         `json:"assetId,omitempty"`
	DatabaseName string         `json:"database,omitempty"`
	SchemaName   string         `json:"schema,omitempty"`
	Shared       bool           `json:"shared"`
	Cells        []NotebookCell `json:"cells"`
	OwnerID      string         `json:"ownerId"`
	OwnerName    string         `json:"ownerName"`
	UpdatedMs    int64          `json:"updatedMs"`
}

func (s *Server) registerNotebookRoutes(mux *http.ServeMux) {
	mux.HandleFunc("GET /api/v1/notebooks", s.rbac.Middleware("query:read", s.handleListNotebooks))
	mux.HandleFunc("POST /api/v1/notebooks", s.rbac.Middleware("query:read", s.handleSaveNotebook))
	mux.HandleFunc("DELETE /api/v1/notebooks/{id}", s.rbac.Middleware("query:read", s.handleDeleteNotebook))
}

func (s *Server) loadNotebooks(ctx context.Context) []SQLNotebook {
	if s.store == nil {
		return []SQLNotebook{}
	}
	raw, err := s.store.GetSetting(ctx, sqlNotebooksSettingKey)
	if err != nil || strings.TrimSpace(raw) == "" {
		return []SQLNotebook{}
	}
	var list []SQLNotebook
	if err := json.Unmarshal([]byte(raw), &list); err != nil {
		return []SQLNotebook{}
	}
	return list
}

func (s *Server) saveNotebooks(ctx context.Context, list []SQLNotebook) error {
	raw, err := json.Marshal(list)
	if err != nil {
		return err
	}
	return s.store.SetSetting(ctx, sqlNotebooksSettingKey, string(raw))
}

func (s *Server) handleListNotebooks(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	all := s.loadNotebooks(r.Context())
	visible := make([]SQLNotebook, 0, len(all))
	for _, nb := range all {
		if nb.Shared || (p != nil && (p.IsSuperAdmin || nb.OwnerID == p.User.ID)) {
			visible = append(visible, nb)
		}
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": visible})
}

func (s *Server) handleSaveNotebook(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req SQLNotebook
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	req.Title = strings.TrimSpace(req.Title)
	if req.Title == "" {
		writeError(w, http.StatusBadRequest, "bad_request", "笔记本标题不能为空")
		return
	}
	if len(req.Cells) > 50 {
		writeError(w, http.StatusBadRequest, "too_many_cells", "单个笔记本最多支持 50 个 Cell")
		return
	}
	for i := range req.Cells {
		if strings.TrimSpace(req.Cells[i].ID) == "" {
			req.Cells[i].ID = db.NewUUIDv7()
		}
		if req.Cells[i].Kind != "markdown" && req.Cells[i].Kind != "sql" {
			req.Cells[i].Kind = "sql"
		}
	}

	all := s.loadNotebooks(r.Context())
	now := time.Now().UnixMilli()
	req.UpdatedMs = now
	found := false
	for i := range all {
		if all[i].ID == req.ID && req.ID != "" {
			if p != nil && !p.IsSuperAdmin && all[i].OwnerID != p.User.ID {
				writeError(w, http.StatusForbidden, "forbidden", "无权修改他人的笔记本")
				return
			}
			req.OwnerID = all[i].OwnerID
			req.OwnerName = all[i].OwnerName
			all[i] = req
			found = true
			break
		}
	}
	if !found {
		req.ID = db.NewUUIDv7()
		if p != nil {
			req.OwnerID = p.User.ID
			req.OwnerName = firstString(p.User.DisplayName, p.User.Username)
		}
		all = append([]SQLNotebook{req}, all...)
	}
	if len(all) > 200 {
		all = all[:200]
	}
	if err := s.saveNotebooks(r.Context(), all); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"item": req})
}

func (s *Server) handleDeleteNotebook(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	id := strings.TrimSpace(r.PathValue("id"))
	all := s.loadNotebooks(r.Context())
	next := make([]SQLNotebook, 0, len(all))
	deleted := false
	for _, nb := range all {
		if nb.ID == id {
			if p != nil && !p.IsSuperAdmin && nb.OwnerID != p.User.ID {
				writeError(w, http.StatusForbidden, "forbidden", "无权删除他人的笔记本")
				return
			}
			deleted = true
			continue
		}
		next = append(next, nb)
	}
	if !deleted {
		writeError(w, http.StatusNotFound, "not_found", "笔记本不存在")
		return
	}
	if err := s.saveNotebooks(r.Context(), next); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true, "id": id})
}
