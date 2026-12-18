package httpapi

import (
	"context"
	"net/http"
	"strconv"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

func (s *Server) pushUserNotificationCount(ctx context.Context, userID string) {
	if s.events == nil || s.store == nil || userID == "" {
		return
	}
	cnt, err := s.store.CountUnreadUserNotifications(ctx, userID)
	if err != nil {
		return
	}
	s.events.PublishToUser(userID, "notification.unread_count", map[string]any{
		"count": cnt,
	})
}

func (s *Server) createAndPushNotification(ctx context.Context, n db.UserNotification) {
	if s.store == nil || strings.TrimSpace(n.UserID) == "" {
		return
	}
	created, err := s.store.CreateUserNotification(ctx, n)
	if err != nil {
		return
	}
	if s.events != nil {
		s.events.PublishToUser(created.UserID, "notification.new", map[string]any{
			"notification": created,
		})
		s.pushUserNotificationCount(ctx, created.UserID)
	}
}

func (s *Server) handleListNotifications(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	q := r.URL.Query()
	unreadOnly := strings.EqualFold(strings.TrimSpace(q.Get("unreadOnly")), "true") || q.Get("unreadOnly") == "1"
	category := strings.TrimSpace(q.Get("category"))
	limit := 50
	if raw := strings.TrimSpace(q.Get("limit")); raw != "" {
		if v, err := strconv.Atoi(raw); err == nil && v > 0 {
			limit = v
		}
	}
	items, err := s.store.ListUserNotifications(r.Context(), p.User.ID, unreadOnly, category, limit)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	unreadCount, err := s.store.CountUnreadUserNotifications(r.Context(), p.User.ID)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"items":       items,
		"unreadCount": unreadCount,
	})
}

func (s *Server) handleMarkNotificationsRead(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		IDs []string `json:"ids"`
		All bool     `json:"all"`
	}
	if r.ContentLength != 0 {
		if err := decodeJSON(r, &req); err != nil {
			writeError(w, http.StatusBadRequest, "bad_request", err.Error())
			return
		}
	}
	updated, err := s.store.MarkUserNotificationsRead(r.Context(), p.User.ID, req.IDs, req.All || len(req.IDs) == 0)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "update_failed", err.Error())
		return
	}
	unreadCount, _ := s.store.CountUnreadUserNotifications(r.Context(), p.User.ID)
	s.pushUserNotificationCount(r.Context(), p.User.ID)
	writeJSON(w, http.StatusOK, map[string]any{
		"updated":     updated,
		"unreadCount": unreadCount,
	})
}
