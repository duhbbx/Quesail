package httpapi

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/events"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

func (s *Server) computeUserPendingCount(ctx context.Context, userID string, isSuperAdmin bool) (int, error) {
	if s.ticket == nil || s.store == nil || userID == "" {
		return 0, nil
	}
	p, err := s.rbac.LoadPrincipal(ctx, userID)
	if err != nil {
		return 0, err
	}
	canApproveAll := isSuperAdmin || p.IsSuperAdmin || p.HasCapability("ticket:approve")
	var projIDs []string
	if !canApproveAll {
		projIDs, err = s.rbac.AccessibleProjectIDs(ctx, p)
		if err != nil {
			return 0, err
		}
		if len(projIDs) == 0 {
			return 0, nil
		}
	}
	items, err := s.store.ListTickets(ctx, db.TicketFilter{
		ProjectIDs: projIDs,
		State:      "pending",
		Limit:      500,
	})
	if err != nil {
		return 0, err
	}
	pending, err := s.ticket.FilterPendingForUser(ctx, items, userID, isSuperAdmin || p.IsSuperAdmin)
	if err != nil {
		return 0, err
	}
	return len(pending), nil
}

func (s *Server) pushTicketEvents(tkt db.Ticket, reason string) {
	s.notifyTicketAsync(tkt, reason)
	if s.events == nil {
		return
	}
	s.events.Broadcast("ticket.updated", map[string]any{
		"ticketId":    tkt.ID,
		"ticketNo":    tkt.TicketNo,
		"ticketState": tkt.TicketState,
		"reason":      reason,
	})
	users := s.events.ConnectedUsers()
	if len(users) == 0 {
		return
	}
	baseCtx := s.bgCtx
	if baseCtx == nil {
		baseCtx = context.Background()
	}
	go func() {
		ctx, cancel := context.WithTimeout(baseCtx, 5*time.Second)
		defer cancel()
		for _, u := range users {
			if ctx.Err() != nil {
				return
			}
			cnt, err := s.computeUserPendingCount(ctx, u.UserID, u.IsSuperAdmin)
			if err != nil {
				continue
			}
			s.events.PublishToUser(u.UserID, "ticket.pending_count", map[string]any{
				"count": cnt,
			})
		}
	}()
}

func (s *Server) handleIssueWSTicket(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if s.wsTickets == nil {
		writeError(w, http.StatusInternalServerError, "ws_ticket_unavailable", "WS 票据服务未初始化")
		return
	}
	tkt, err := s.wsTickets.Issue(p.User.ID)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "ws_ticket_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"ticket":       tkt,
		"expiresInSec": 15,
	})
}

func writeSSEPayload(w http.ResponseWriter, flusher http.Flusher, ev events.Event) {
	raw, _ := json.Marshal(ev)
	if ev.ID != "" {
		fmt.Fprintf(w, "id: %s\n", ev.ID)
	}
	fmt.Fprintf(w, "event: %s\ndata: %s\n\n", ev.Type, string(raw))
	flusher.Flush()
}

func (s *Server) handleEventStreamSSE(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	flusher, ok := w.(http.Flusher)
	if !ok {
		writeError(w, http.StatusInternalServerError, "sse_unsupported", "当前响应不支持流式推送")
		return
	}
	w.Header().Set("Content-Type", "text/event-stream")
	w.Header().Set("Cache-Control", "no-cache")
	w.Header().Set("Connection", "keep-alive")
	w.Header().Set("X-Accel-Buffering", "no")

	ch, unsub := s.events.Subscribe(p.User.ID, p.IsSuperAdmin)
	defer unsub()

	now := time.Now().UnixMilli()
	writeSSEPayload(w, flusher, events.Event{
		ID:          fmt.Sprintf("%d-init", now),
		Type:        "connected",
		TimestampMs: now,
		Payload:     map[string]any{"userId": p.User.ID},
	})
	if cnt, err := s.computeUserPendingCount(r.Context(), p.User.ID, p.IsSuperAdmin); err == nil {
		writeSSEPayload(w, flusher, events.Event{
			ID:          fmt.Sprintf("%d-cnt", time.Now().UnixMilli()),
			Type:        "ticket.pending_count",
			TimestampMs: time.Now().UnixMilli(),
			Payload:     map[string]any{"count": cnt},
		})
	}

	if canReviewAccessRequests(p) && s.store != nil {
		if cnt, err := s.store.CountPendingDBAccessRequests(r.Context()); err == nil {
			writeSSEPayload(w, flusher, events.Event{
				ID:          fmt.Sprintf("%d-dar", time.Now().UnixMilli()),
				Type:        "access_request.pending_count",
				TimestampMs: time.Now().UnixMilli(),
				Payload:     map[string]any{"count": cnt},
			})
		}
	}

	pingTicker := time.NewTicker(25 * time.Second)
	defer pingTicker.Stop()

	for {
		select {
		case <-r.Context().Done():
			return
		case <-pingTicker.C:
			_, _ = fmt.Fprint(w, ": ping\n\n")
			flusher.Flush()
		case ev, open := <-ch:
			if !open {
				return
			}
			writeSSEPayload(w, flusher, ev)
		}
	}
}
