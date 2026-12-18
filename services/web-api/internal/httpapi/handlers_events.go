package httpapi

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"strings"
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

func (s *Server) computeUserRejectedInfo(ctx context.Context, userID string) (int, []string, error) {
	if s.store == nil || userID == "" {
		return 0, []string{}, nil
	}
	ids, err := s.store.ListUnreadRejectedTicketIDs(ctx, userID)
	if err != nil {
		return 0, nil, err
	}
	if ids == nil {
		ids = []string{}
	}
	return len(ids), ids, nil
}

func (s *Server) pushUserRejectedCount(ctx context.Context, userID string) {
	if s.events == nil || userID == "" {
		return
	}
	cnt, ids, err := s.computeUserRejectedInfo(ctx, userID)
	if err != nil {
		return
	}
	s.events.PublishToUser(userID, "ticket.rejected_count", map[string]any{
		"count":     cnt,
		"ticketIds": ids,
	})
}

func (s *Server) pushTicketEvents(tkt db.Ticket, reason string) {
	s.notifyTicketAsync(tkt, reason)
	baseCtx := s.bgCtx
	if baseCtx == nil {
		baseCtx = context.Background()
	}
	syncCtx, syncCancel := context.WithTimeout(baseCtx, 3*time.Second)
	s.emitTicketUserNotifications(syncCtx, tkt, reason)
	syncCancel()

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
	isRejected := reason == "rejected" || tkt.TicketState == "rejected"
	if len(users) == 0 && !isRejected {
		return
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

		if isRejected && tkt.ApplicantID != "" && ctx.Err() == nil {
			s.pushUserRejectedCount(ctx, tkt.ApplicantID)
			var approverName, remark string
			if s.store != nil {
				if approvals, aErr := s.store.ListTicketApprovals(ctx, tkt.ID); aErr == nil {
					for i := len(approvals) - 1; i >= 0; i-- {
						if approvals[i].Decision == "reject" {
							remark = approvals[i].Remark
							if u, uErr := s.store.GetUserByID(ctx, approvals[i].ApproverID); uErr == nil {
								approverName = u.DisplayName
								if approverName == "" {
									approverName = u.Username
								}
							}
							break
						}
					}
				}
			}
			s.events.PublishToUser(tkt.ApplicantID, "ticket.rejected", map[string]any{
				"ticketId":     tkt.ID,
				"ticketNo":     tkt.TicketNo,
				"title":        tkt.Title,
				"approverName": approverName,
				"remark":       remark,
			})
		}
	}()
}

func (s *Server) emitTicketUserNotifications(ctx context.Context, tkt db.Ticket, reason string) {
	if s.store == nil || s.ticket == nil || ctx.Err() != nil {
		return
	}
	resolveUserLabel := func(uid string) string {
		if uid == "" {
			return ""
		}
		if u, err := s.store.GetUserByID(ctx, uid); err == nil {
			return firstString(u.DisplayName, u.Username)
		}
		return ""
	}
	switch reason {
	case "created", "rollback_created":
		if approvers, err := s.ticket.ResolveCurrentApprovers(ctx, tkt); err == nil {
			applicantLabel := firstString(tkt.ApplicantName, resolveUserLabel(tkt.ApplicantID))
			for _, uid := range approvers {
				if uid == "" || uid == tkt.ApplicantID {
					continue
				}
				s.createAndPushNotification(ctx, db.UserNotification{
					UserID:   uid,
					Category: "ticket_pending",
					Severity: "info",
					Title:    fmt.Sprintf("待审批工单：%s", tkt.TicketNo),
					Body:     fmt.Sprintf("%s 提交了「%s」（%s）", applicantLabel, tkt.Title, strings.ToUpper(tkt.EnvTier)),
					RefKind:  "ticket",
					RefID:    tkt.ID,
				})
			}
		}
	case "approved":
		if tkt.TicketState == "approved" && tkt.ApplicantID != "" {
			s.createAndPushNotification(ctx, db.UserNotification{
				UserID:   tkt.ApplicantID,
				Category: "ticket_approved",
				Severity: "success",
				Title:    fmt.Sprintf("工单已审批通过：%s", tkt.TicketNo),
				Body:     fmt.Sprintf("您发起的「%s」已通过审批，可执行上线。", tkt.Title),
				RefKind:  "ticket",
				RefID:    tkt.ID,
			})
		} else if tkt.TicketState == "pending" {
			if approvers, err := s.ticket.ResolveCurrentApprovers(ctx, tkt); err == nil {
				for _, uid := range approvers {
					if uid == "" || uid == tkt.ApplicantID {
						continue
					}
					s.createAndPushNotification(ctx, db.UserNotification{
						UserID:   uid,
						Category: "ticket_pending",
						Severity: "info",
						Title:    fmt.Sprintf("流转至您的待审批工单：%s", tkt.TicketNo),
						Body:     fmt.Sprintf("「%s」已进入下一审批节点，请处理。", tkt.Title),
						RefKind:  "ticket",
						RefID:    tkt.ID,
					})
				}
			}
		}
	case "rejected":
		if tkt.ApplicantID != "" {
			var approverName, remark string
			if approvals, aErr := s.store.ListTicketApprovals(ctx, tkt.ID); aErr == nil {
				for i := len(approvals) - 1; i >= 0; i-- {
					if approvals[i].Decision == "reject" {
						remark = approvals[i].Remark
						approverName = resolveUserLabel(approvals[i].ApproverID)
						break
					}
				}
			}
			body := fmt.Sprintf("「%s」已被 %s 驳回", tkt.Title, firstString(approverName, "审批人"))
			if remark != "" {
				body += "：" + remark
			}
			s.createAndPushNotification(ctx, db.UserNotification{
				UserID:   tkt.ApplicantID,
				Category: "ticket_rejected",
				Severity: "error",
				Title:    fmt.Sprintf("工单被驳回：%s", tkt.TicketNo),
				Body:     body,
				RefKind:  "ticket",
				RefID:    tkt.ID,
			})
		}
	case "executed":
		if tkt.ApplicantID != "" {
			isFailed := tkt.TicketState == "failed"
			cat := "ticket_executed"
			sev := "success"
			title := fmt.Sprintf("工单执行成功：%s", tkt.TicketNo)
			if isFailed {
				cat = "ticket_failed"
				sev = "error"
				title = fmt.Sprintf("工单执行失败：%s", tkt.TicketNo)
			}
			s.createAndPushNotification(ctx, db.UserNotification{
				UserID:   tkt.ApplicantID,
				Category: cat,
				Severity: sev,
				Title:    title,
				Body:     fmt.Sprintf("工单「%s」当前状态：%s", tkt.Title, tkt.TicketState),
				RefKind:  "ticket",
				RefID:    tkt.ID,
			})
		}
	case "transferred":
		if approvers, err := s.ticket.ResolveCurrentApprovers(ctx, tkt); err == nil {
			for _, uid := range approvers {
				if uid == "" {
					continue
				}
				s.createAndPushNotification(ctx, db.UserNotification{
					UserID:   uid,
					Category: "ticket_transfer",
					Severity: "warning",
					Title:    fmt.Sprintf("收到转交审批工单：%s", tkt.TicketNo),
					Body:     fmt.Sprintf("工单「%s」已转交由您审批处理。", tkt.Title),
					RefKind:  "ticket",
					RefID:    tkt.ID,
				})
			}
		}
	case "commented":
		approvals, _ := s.store.ListTicketApprovals(ctx, tkt.ID)
		var lastComment db.TicketApproval
		for i := len(approvals) - 1; i >= 0; i-- {
			if approvals[i].Decision == "comment" {
				lastComment = approvals[i]
				break
			}
		}
		commenterLabel := firstString(resolveUserLabel(lastComment.ApproverID), "成员")
		recipients := map[string]bool{}
		if tkt.ApplicantID != "" && tkt.ApplicantID != lastComment.ApproverID {
			recipients[tkt.ApplicantID] = true
		}
		if approvers, err := s.ticket.ResolveCurrentApprovers(ctx, tkt); err == nil {
			for _, uid := range approvers {
				if uid != "" && uid != lastComment.ApproverID {
					recipients[uid] = true
				}
			}
		}
		for uid := range recipients {
			s.createAndPushNotification(ctx, db.UserNotification{
				UserID:   uid,
				Category: "ticket_comment",
				Severity: "info",
				Title:    fmt.Sprintf("工单新评论：%s", tkt.TicketNo),
				Body:     fmt.Sprintf("%s 在「%s」中评论：%s", commenterLabel, tkt.Title, lastComment.Remark),
				RefKind:  "ticket",
				RefID:    tkt.ID,
			})
		}
	case "cancelled":
		if approvers, err := s.ticket.ResolveCurrentApprovers(ctx, tkt); err == nil {
			for _, uid := range approvers {
				if uid == "" || uid == tkt.ApplicantID {
					continue
				}
				s.createAndPushNotification(ctx, db.UserNotification{
					UserID:   uid,
					Category: "ticket_cancelled",
					Severity: "info",
					Title:    fmt.Sprintf("工单已撤回：%s", tkt.TicketNo),
					Body:     fmt.Sprintf("发起人已主动撤回工单「%s」。", tkt.Title),
					RefKind:  "ticket",
					RefID:    tkt.ID,
				})
			}
		}
	}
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
	if rejCnt, rejIDs, err := s.computeUserRejectedInfo(r.Context(), p.User.ID); err == nil {
		writeSSEPayload(w, flusher, events.Event{
			ID:          fmt.Sprintf("%d-rej", time.Now().UnixMilli()),
			Type:        "ticket.rejected_count",
			TimestampMs: time.Now().UnixMilli(),
			Payload:     map[string]any{"count": rejCnt, "ticketIds": rejIDs},
		})
	}
	if s.store != nil {
		if nCnt, err := s.store.CountUnreadUserNotifications(r.Context(), p.User.ID); err == nil {
			writeSSEPayload(w, flusher, events.Event{
				ID:          fmt.Sprintf("%d-notif", time.Now().UnixMilli()),
				Type:        "notification.unread_count",
				TimestampMs: time.Now().UnixMilli(),
				Payload:     map[string]any{"count": nCnt},
			})
		}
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
