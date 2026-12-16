package httpapi

import (
	"errors"
	"net/http"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

func (s *Server) handleListSavedQueries(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	items, err := s.store.ListSavedQueries(r.Context(), actor.User.Username)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleUpsertSavedQuery(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req db.SavedQuery
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.Title) == "" || strings.TrimSpace(req.SQLText) == "" {
		writeError(w, http.StatusBadRequest, "missing_fields", "查询标题和 SQL 内容不能为空")
		return
	}
	req.CreatedBy = actor.User.Username
	saved, err := s.store.UpsertSavedQuery(r.Context(), req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"item": saved})
}

func (s *Server) handleDeleteSavedQuery(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	id := r.PathValue("queryId")
	err := s.store.DeleteSavedQuery(r.Context(), id, actor.User.Username, actor.IsSuperAdmin)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "保存查询不存在")
		return
	}
	if errors.Is(err, db.ErrConflict) {
		writeError(w, http.StatusForbidden, "forbidden", "仅创建者或超级管理员可删除该查询")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "delete_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true})
}
