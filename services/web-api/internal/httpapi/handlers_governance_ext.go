package httpapi

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/ticket"
)

const (
	ticketGovernancePolicyKey = "ticket_governance_policy"
	approverDelegationsKey    = "approver_delegations"
)

// TicketGovernancePolicy controls SLA escalation, approved ticket validity, and quick rejection tags.
type TicketGovernancePolicy struct {
	PendingSLAHours    int      `json:"pendingSlaHours"`
	ApprovedValidHours int      `json:"approvedValidHours"`
	AutoExpireApproved bool     `json:"autoExpireApproved"`
	EscalationRoleCode string   `json:"escalationRoleCode"`
	QuickRejectReasons []string `json:"quickRejectReasons"`
}

// ApproverDelegation defines a time-bounded out-of-office approval proxy rule.
type ApproverDelegation struct {
	ID            string `json:"id"`
	DelegatorID   string `json:"delegatorId"`
	DelegatorName string `json:"delegatorName,omitempty"`
	DelegateID    string `json:"delegateId"`
	DelegateName  string `json:"delegateName,omitempty"`
	StartMs       int64  `json:"startMs"`
	EndMs         int64  `json:"endMs"`
	Reason        string `json:"reason,omitempty"`
	Enabled       bool   `json:"enabled"`
	CreatedMs     int64  `json:"createdMs"`
}

func defaultTicketGovernancePolicy() TicketGovernancePolicy {
	return TicketGovernancePolicy{
		PendingSLAHours:    24,
		ApprovedValidHours: 72,
		AutoExpireApproved: true,
		EscalationRoleCode: "super_admin",
		QuickRejectReasons: []string{
			"缺少回滚脚本或变更前快照",
			"缺少高危 WHERE 条件或影响行数过大",
			"请在业务低峰期或维护窗口重新提交",
			"表结构变更规范不符（缺主键/索引规范）",
			"需要先经过测试环境回归验证",
		},
	}
}

func (s *Server) loadTicketGovernancePolicy(ctx context.Context) TicketGovernancePolicy {
	pol := defaultTicketGovernancePolicy()
	if s.store == nil {
		return pol
	}
	raw, err := s.store.GetSetting(ctx, ticketGovernancePolicyKey)
	if err == nil && strings.TrimSpace(raw) != "" {
		_ = json.Unmarshal([]byte(raw), &pol)
	}
	if pol.PendingSLAHours <= 0 {
		pol.PendingSLAHours = 24
	}
	if pol.ApprovedValidHours <= 0 {
		pol.ApprovedValidHours = 72
	}
	if len(pol.QuickRejectReasons) == 0 {
		pol.QuickRejectReasons = defaultTicketGovernancePolicy().QuickRejectReasons
	}
	return pol
}

func (s *Server) loadApproverDelegations(ctx context.Context) []ApproverDelegation {
	if s.store == nil {
		return nil
	}
	raw, err := s.store.GetSetting(ctx, approverDelegationsKey)
	if err != nil || strings.TrimSpace(raw) == "" {
		return []ApproverDelegation{}
	}
	var list []ApproverDelegation
	_ = json.Unmarshal([]byte(raw), &list)
	if list == nil {
		list = []ApproverDelegation{}
	}
	return list
}

func (s *Server) saveApproverDelegations(ctx context.Context, list []ApproverDelegation) error {
	raw, _ := json.Marshal(list)
	return s.store.SetSetting(ctx, approverDelegationsKey, string(raw))
}

func (s *Server) resolveActiveDelegatesForUsers(ctx context.Context, userIDs []string) []string {
	if len(userIDs) == 0 {
		return nil
	}
	list := s.loadApproverDelegations(ctx)
	if len(list) == 0 {
		return nil
	}
	now := time.Now().UnixMilli()
	wanted := map[string]bool{}
	for _, uid := range userIDs {
		if uid != "" {
			wanted[uid] = true
		}
	}
	seen := map[string]bool{}
	var out []string
	for _, d := range list {
		if !d.Enabled || !wanted[d.DelegatorID] || strings.TrimSpace(d.DelegateID) == "" {
			continue
		}
		if d.StartMs > 0 && now < d.StartMs {
			continue
		}
		if d.EndMs > 0 && now > d.EndMs {
			continue
		}
		if !seen[d.DelegateID] {
			seen[d.DelegateID] = true
			out = append(out, d.DelegateID)
		}
	}
	return out
}

func (s *Server) handleRunTicketPostCheck(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	rep, err := s.ticket.RunPostCheck(r.Context(), r.PathValue("ticketId"), actor.User.ID)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "工单不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusBadRequest, "post_check_failed", err.Error())
		return
	}
	if detail, dErr := s.ticket.GetDetail(r.Context(), r.PathValue("ticketId")); dErr == nil {
		s.enrichTicketDetail(r.Context(), &detail)
		writeJSON(w, http.StatusOK, map[string]any{
			"postCheck": rep,
			"ticket":    detail.Ticket,
			"detail":    detail,
		})
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"postCheck": rep})
}

func (s *Server) handleBatchApproveTickets(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req struct {
		TicketIDs []string `json:"ticketIds"`
		Decision  string   `json:"decision"` // approve | reject
		Remark    string   `json:"remark"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	decision := strings.ToLower(strings.TrimSpace(req.Decision))
	if decision != "approve" && decision != "reject" {
		writeError(w, http.StatusBadRequest, "invalid_decision", "批量审批仅支持 approve 或 reject")
		return
	}
	if len(req.TicketIDs) == 0 {
		writeError(w, http.StatusBadRequest, "missing_tickets", "请选择至少一条待审批工单")
		return
	}
	if len(req.TicketIDs) > 50 {
		req.TicketIDs = req.TicketIDs[:50]
	}

	// Enforce step-up MFA once if batch includes any prod approval.
	if decision == "approve" {
		hasProd := false
		for _, tid := range req.TicketIDs {
			if tkt, gErr := s.store.GetTicketByID(r.Context(), tid); gErr == nil && strings.EqualFold(tkt.EnvTier, "prod") {
				hasProd = true
				break
			}
		}
		if hasProd {
			if !s.requireSensitiveOpMFA(w, r, actor, "批量审批生产变更工单") {
				return
			}
		}
	}

	type batchFailure struct {
		TicketID string `json:"ticketId"`
		TicketNo string `json:"ticketNo,omitempty"`
		Error    string `json:"error"`
	}
	succeeded := make([]db.Ticket, 0, len(req.TicketIDs))
	failed := make([]batchFailure, 0)
	evReason := "approved"
	if decision == "reject" {
		evReason = "rejected"
	}

	for _, tid := range req.TicketIDs {
		tktMeta, _ := s.store.GetTicketByID(r.Context(), tid)
		updated, err := s.ticket.Approve(r.Context(), tid, actor.User, ticket.ApproveRequest{
			Decision: decision,
			Remark:   req.Remark,
		}, clientIP(r))
		if err != nil {
			failed = append(failed, batchFailure{
				TicketID: tid,
				TicketNo: tktMeta.TicketNo,
				Error:    err.Error(),
			})
			continue
		}
		single := []db.Ticket{updated}
		s.enrichTickets(r.Context(), single)
		updated = single[0]
		s.pushTicketEvents(updated, evReason)
		succeeded = append(succeeded, updated)
	}

	writeJSON(w, http.StatusOK, map[string]any{
		"succeededCount": len(succeeded),
		"failedCount":    len(failed),
		"succeeded":      succeeded,
		"failed":         failed,
	})
}

func (s *Server) handleGetTicketGovernancePolicy(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{"policy": s.loadTicketGovernancePolicy(r.Context())})
}

func (s *Server) handlePutTicketGovernancePolicy(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req TicketGovernancePolicy
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if req.PendingSLAHours <= 0 {
		req.PendingSLAHours = 24
	}
	if req.ApprovedValidHours <= 0 {
		req.ApprovedValidHours = 72
	}
	cleanReasons := make([]string, 0, len(req.QuickRejectReasons))
	for _, sItem := range req.QuickRejectReasons {
		if trimmed := strings.TrimSpace(sItem); trimmed != "" {
			cleanReasons = append(cleanReasons, trimmed)
		}
	}
	if len(cleanReasons) == 0 {
		cleanReasons = defaultTicketGovernancePolicy().QuickRejectReasons
	}
	req.QuickRejectReasons = cleanReasons
	raw, _ := json.Marshal(req)
	if err := s.store.SetSetting(r.Context(), ticketGovernancePolicyKey, string(raw)); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "rbac", "update_ticket_governance_policy", "medium", clientIP(r), req)
	writeJSON(w, http.StatusOK, map[string]any{"policy": req})
}

func (s *Server) handleListTicketDelegations(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	list := s.loadApproverDelegations(r.Context())
	if !actor.IsSuperAdmin && !actor.HasCapability("policies:manage") {
		filtered := make([]ApproverDelegation, 0)
		for _, d := range list {
			if d.DelegatorID == actor.User.ID || d.DelegateID == actor.User.ID {
				filtered = append(filtered, d)
			}
		}
		list = filtered
	}
	for i := range list {
		if list[i].DelegatorName == "" {
			if u, err := s.store.GetUserByID(r.Context(), list[i].DelegatorID); err == nil {
				list[i].DelegatorName = firstString(u.DisplayName, u.Username)
			}
		}
		if list[i].DelegateName == "" {
			if u, err := s.store.GetUserByID(r.Context(), list[i].DelegateID); err == nil {
				list[i].DelegateName = firstString(u.DisplayName, u.Username)
			}
		}
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": list})
}

func (s *Server) handleUpsertTicketDelegation(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req ApproverDelegation
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.DelegatorID) == "" {
		req.DelegatorID = actor.User.ID
	}
	if req.DelegatorID != actor.User.ID && !actor.IsSuperAdmin && !actor.HasCapability("policies:manage") {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员可为他人配置审批代理")
		return
	}
	if strings.TrimSpace(req.DelegateID) == "" || req.DelegateID == req.DelegatorID {
		writeError(w, http.StatusBadRequest, "invalid_delegate", "请选择其他有效成员作为审批代理人")
		return
	}
	if _, err := s.store.GetUserByID(r.Context(), req.DelegateID); err != nil {
		writeError(w, http.StatusBadRequest, "delegate_not_found", "代理审批人不存在")
		return
	}
	if req.StartMs <= 0 {
		req.StartMs = time.Now().UnixMilli()
	}
	if req.EndMs <= req.StartMs {
		req.EndMs = req.StartMs + 7*24*3600*1000
	}
	req.ID = firstString(strings.TrimSpace(req.ID), db.NewUUIDv7())
	req.CreatedMs = time.Now().UnixMilli()
	if delegatorUser, err := s.store.GetUserByID(r.Context(), req.DelegatorID); err == nil {
		req.DelegatorName = firstString(delegatorUser.DisplayName, delegatorUser.Username)
	}
	if delegateUser, err := s.store.GetUserByID(r.Context(), req.DelegateID); err == nil {
		req.DelegateName = firstString(delegateUser.DisplayName, delegateUser.Username)
	}

	list := s.loadApproverDelegations(r.Context())
	replaced := false
	for i := range list {
		if list[i].ID == req.ID {
			list[i] = req
			replaced = true
			break
		}
	}
	if !replaced {
		list = append(list, req)
	}
	if err := s.saveApproverDelegations(r.Context(), list); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "ticket", "upsert_delegation", "medium", clientIP(r), req)
	writeJSON(w, http.StatusOK, map[string]any{"item": req})
}

func (s *Server) handleDeleteTicketDelegation(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	id := r.PathValue("delegationId")
	list := s.loadApproverDelegations(r.Context())
	next := make([]ApproverDelegation, 0, len(list))
	found := false
	for _, d := range list {
		if d.ID == id {
			if d.DelegatorID != actor.User.ID && !actor.IsSuperAdmin && !actor.HasCapability("policies:manage") {
				writeError(w, http.StatusForbidden, "forbidden", "无权删除他人的审批代理规则")
				return
			}
			found = true
			continue
		}
		next = append(next, d)
	}
	if !found {
		writeError(w, http.StatusNotFound, "not_found", "代理规则不存在")
		return
	}
	if err := s.saveApproverDelegations(r.Context(), next); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true})
}

// sweepTicketGovernanceSLA escalates overdue pending tickets and expires stale unexecuted approved tickets.
func (s *Server) sweepTicketGovernanceSLA(ctx context.Context) {
	if ctx.Err() != nil || s.store == nil || s.ticket == nil {
		return
	}
	pol := s.loadTicketGovernancePolicy(ctx)
	now := time.Now().UnixMilli()

	// 1. Check overdue pending approvals -> escalate SLA alert
	pendingSLAMs := int64(pol.PendingSLAHours) * 3600 * 1000
	if pendingSLAMs > 0 {
		if pendingList, err := s.store.ListTickets(ctx, db.TicketFilter{State: "pending", Limit: 500}); err == nil {
			for _, tk := range pendingList {
				if now-tk.CreatedMs < pendingSLAMs {
					continue
				}
				var pl ticket.Payload
				_ = json.Unmarshal(tk.PayloadJSON, &pl)
				if pl.SlaNotifiedAtMs > 0 {
					continue
				}
				pl.SlaNotifiedAtMs = now
				if rawPl, mErr := json.Marshal(pl); mErr == nil {
					_ = s.store.UpdateTicketPayload(ctx, tk.ID, rawPl)
				}
				approvers, _ := s.ticket.ResolveCurrentApprovers(ctx, tk)
				if pol.EscalationRoleCode != "" {
					if roleUsers, rErr := s.store.ListUserIDsByRoleCode(ctx, pol.EscalationRoleCode, tk.ProjectID); rErr == nil {
						approvers = append(approvers, roleUsers...)
					}
				}
				seen := map[string]bool{}
				for _, uid := range approvers {
					if uid == "" || seen[uid] {
						continue
					}
					seen[uid] = true
					s.createAndPushNotification(ctx, db.UserNotification{
						UserID:   uid,
						Category: "ticket_pending",
						Severity: "warning",
						Title:    fmt.Sprintf("工单审批超时催办 %s", tk.TicketNo),
						Body:     fmt.Sprintf("工单「%s」已超过 %d 小时未审批，请及时处理。", tk.Title, pol.PendingSLAHours),
						RefKind:  "ticket",
						RefID:    tk.ID,
					})
				}
			}
		}
	}

	// 2. Check stale approved tickets past validity window -> mark cancelled/expired
	approvedValidMs := int64(pol.ApprovedValidHours) * 3600 * 1000
	if pol.AutoExpireApproved && approvedValidMs > 0 {
		if approvedList, err := s.store.ListTickets(ctx, db.TicketFilter{State: "approved", Limit: 500}); err == nil {
			for _, tk := range approvedList {
				if now-tk.UpdatedMs < approvedValidMs {
					continue
				}
				if _, aErr := s.store.AddTicketApproval(ctx, db.TicketApproval{
					TicketID:   tk.ID,
					NodeID:     tk.CurNodeID,
					ApproverID: "system-sla",
					Decision:   "cancel",
					Remark:     fmt.Sprintf("已审批超过 %d 小时未执行，系统按 SLA 策略自动作废以防陈旧变更误执行", pol.ApprovedValidHours),
				}); aErr == nil {
					_ = s.store.UpdateTicketState(ctx, tk.ID, tk.CurNodeID, "cancelled", tk.ExecLogJSON)
					if updated, gErr := s.store.GetTicketByID(ctx, tk.ID); gErr == nil {
						s.pushTicketEvents(updated, "cancelled")
					}
				}
			}
		}
	}
}
