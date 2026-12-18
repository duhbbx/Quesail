package httpapi

import (
	"context"
	"encoding/csv"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"strconv"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/crypto"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/ticket"
	"github.com/quesail/quesail/services/web-api/internal/workflow"
)

func (s *Server) handleListWorkflows(w http.ResponseWriter, r *http.Request) {
	tpls, err := s.store.ListWorkflowTemplates(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	type item struct {
		Template db.WorkflowTemplate  `json:"template"`
		Version  *db.WorkflowVersion  `json:"version,omitempty"`
		HasDraft bool                 `json:"hasDraft"`
		Versions []db.WorkflowVersion `json:"versions,omitempty"`
	}
	out := make([]item, 0, len(tpls))
	for _, t := range tpls {
		it := item{Template: t}
		if v, err := s.store.GetWorkflowDraftOrActiveVersion(r.Context(), t.ID); err == nil {
			it.Version = &v
			it.HasDraft = v.VerNum == 0
		}
		if vers, err := s.store.ListWorkflowPublishedVersions(r.Context(), t.ID); err == nil && len(vers) > 0 {
			it.Versions = vers
		}
		out = append(out, it)
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": out})
}

func (s *Server) handleListWorkflowPresets(w http.ResponseWriter, r *http.Request) {
	tpls, err := s.store.ListWorkflowTemplates(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	installedNames := make(map[string]bool, len(tpls))
	for _, t := range tpls {
		installedNames[t.TplName] = true
	}
	type presetOut struct {
		workflow.PresetTemplate
		Installed bool `json:"installed"`
		NodeCount int  `json:"nodeCount"`
	}
	presets := workflow.BuiltInPresets()
	items := make([]presetOut, 0, len(presets))
	for _, p := range presets {
		items = append(items, presetOut{
			PresetTemplate: p,
			Installed:      installedNames[p.Name],
			NodeCount:      len(p.Graph.Nodes),
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleApplyWorkflowPreset(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req struct {
		PresetKey  string `json:"presetKey"`
		ApplyAll   bool   `json:"applyAll"`
		Publish    *bool  `json:"publish"`
		CustomName string `json:"customName"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}

	tpls, err := s.store.ListWorkflowTemplates(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	existing := make(map[string]bool, len(tpls))
	for _, t := range tpls {
		existing[t.TplName] = true
	}

	if req.ApplyAll {
		var created []db.WorkflowTemplate
		var skipped []string
		for _, p := range workflow.BuiltInPresets() {
			if existing[p.Name] {
				skipped = append(skipped, p.Name)
				continue
			}
			shouldPublish := p.AutoPublish
			if req.Publish != nil {
				shouldPublish = *req.Publish
			}
			matchRaw, _ := json.Marshal(p.Match)
			graphRaw, _ := json.Marshal(p.Graph)
			tpl, _, err := s.store.SaveWorkflowDraft(r.Context(), db.WorkflowTemplate{
				TplName:   p.Name,
				IsEnabled: shouldPublish,
				MatchJSON: matchRaw,
			}, graphRaw, actor.User.ID)
			if err != nil {
				writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
				return
			}
			if shouldPublish {
				ver, err := s.store.PublishWorkflowVersion(r.Context(), tpl.ID, graphRaw, actor.User.ID)
				if err != nil {
					writeError(w, http.StatusInternalServerError, "publish_failed", err.Error())
					return
				}
				tpl.ActiveVerID = ver.ID
			}
			created = append(created, tpl)
		}
		writeJSON(w, http.StatusCreated, map[string]any{"created": created, "skipped": skipped})
		return
	}

	p, ok := workflow.FindPreset(req.PresetKey)
	if !ok {
		writeError(w, http.StatusBadRequest, "invalid_preset", "未知的预设审批模板")
		return
	}
	tplName := strings.TrimSpace(req.CustomName)
	if tplName == "" {
		tplName = p.Name
		if existing[tplName] {
			tplName = p.Name + " (副本)"
			suffix := 2
			for existing[tplName] {
				tplName = fmt.Sprintf("%s (副本 %d)", p.Name, suffix)
				suffix++
			}
		}
	}
	shouldPublish := req.Publish != nil && *req.Publish
	matchRaw, _ := json.Marshal(p.Match)
	graphRaw, _ := json.Marshal(p.Graph)
	tpl, ver, err := s.store.SaveWorkflowDraft(r.Context(), db.WorkflowTemplate{
		TplName:   tplName,
		IsEnabled: shouldPublish,
		MatchJSON: matchRaw,
	}, graphRaw, actor.User.ID)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	if shouldPublish {
		pubVer, err := s.store.PublishWorkflowVersion(r.Context(), tpl.ID, graphRaw, actor.User.ID)
		if err != nil {
			writeError(w, http.StatusInternalServerError, "publish_failed", err.Error())
			return
		}
		ver = pubVer
		tpl.ActiveVerID = pubVer.ID
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "rbac", "apply_workflow_preset", "low", clientIP(r), map[string]any{
		"presetKey": p.Key,
		"tplName":   tplName,
		"publish":   shouldPublish,
	})
	writeJSON(w, http.StatusCreated, map[string]any{"template": tpl, "version": ver})
}

func (s *Server) handleSaveWorkflowDraft(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req struct {
		ID        string          `json:"id"`
		TplName   string          `json:"tplName"`
		ProjectID string          `json:"projectId"`
		IsEnabled bool            `json:"isEnabled"`
		Match     json.RawMessage `json:"match"`
		Graph     json.RawMessage `json:"graph"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if req.TplName == "" {
		writeError(w, http.StatusBadRequest, "missing_name", "审批流名称不能为空")
		return
	}
	tpl, ver, err := s.store.SaveWorkflowDraft(r.Context(), db.WorkflowTemplate{
		ID:        req.ID,
		TplName:   req.TplName,
		ProjectID: req.ProjectID,
		IsEnabled: req.IsEnabled,
		MatchJSON: req.Match,
	}, req.Graph, actor.User.ID)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "审批流模板不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusCreated, map[string]any{"template": tpl, "version": ver})
}

func (s *Server) handleValidateWorkflow(w http.ResponseWriter, r *http.Request) {
	wfID := r.PathValue("workflowId")
	var req struct {
		Graph json.RawMessage `json:"graph"`
	}
	_ = decodeJSON(r, &req)
	graphRaw := req.Graph
	if len(graphRaw) == 0 {
		ver, err := s.store.GetWorkflowDraftOrActiveVersion(r.Context(), wfID)
		if err != nil {
			writeError(w, http.StatusNotFound, "not_found", "审批流草稿不存在")
			return
		}
		graphRaw = ver.GraphJSON
	}
	g, err := workflow.ParseGraph(graphRaw)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_graph_json", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, workflow.ValidateGraph(g))
}

func (s *Server) handlePublishWorkflow(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	wfID := r.PathValue("workflowId")
	var req struct {
		Graph json.RawMessage `json:"graph"`
	}
	_ = decodeJSON(r, &req)
	graphRaw := req.Graph
	if len(graphRaw) == 0 {
		ver, err := s.store.GetWorkflowDraftOrActiveVersion(r.Context(), wfID)
		if err != nil {
			writeError(w, http.StatusNotFound, "not_found", "审批流草稿不存在")
			return
		}
		graphRaw = ver.GraphJSON
	}
	g, err := workflow.ParseGraph(graphRaw)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_graph_json", err.Error())
		return
	}
	validation := workflow.ValidateGraph(g)
	if !validation.Valid {
		writeJSON(w, http.StatusBadRequest, map[string]any{
			"error":      map[string]string{"code": "dag_invalid", "message": "审批流 DAG 校验未通过"},
			"validation": validation,
		})
		return
	}
	ver, err := s.store.PublishWorkflowVersion(r.Context(), wfID, graphRaw, actor.User.ID)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "审批流模板不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "publish_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "rbac", "publish_workflow", "medium", clientIP(r), map[string]any{
		"workflowId": wfID,
		"verNum":     ver.VerNum,
	})
	writeJSON(w, http.StatusOK, map[string]any{"version": ver, "validation": validation})
}

func (s *Server) enrichTickets(ctx context.Context, items []db.Ticket) {
	if len(items) == 0 {
		return
	}
	userNames := map[string]string{}
	assetInfo := map[string]db.Asset{}
	resolveUserName := func(uid string) string {
		if uid == "" {
			return ""
		}
		if v, ok := userNames[uid]; ok {
			return v
		}
		name := uid
		if u, err := s.store.GetUserByID(ctx, uid); err == nil {
			if strings.TrimSpace(u.DisplayName) != "" {
				name = u.DisplayName
			} else if strings.TrimSpace(u.Username) != "" {
				name = u.Username
			}
		}
		userNames[uid] = name
		return name
	}
	for i := range items {
		items[i].ApplicantName = resolveUserName(items[i].ApplicantID)
		if items[i].AssetID != "" {
			a, ok := assetInfo[items[i].AssetID]
			if !ok {
				if fetched, err := s.store.GetAssetByID(ctx, items[i].AssetID); err == nil {
					a = fetched
					assetInfo[items[i].AssetID] = fetched
					ok = true
				}
			}
			if ok {
				items[i].AssetName = a.AssetName
				items[i].DriverKey = a.DriverKey
			}
		}
	}
}

func (s *Server) enrichTicketDetail(ctx context.Context, detail *ticket.TicketDetail) {
	if detail == nil {
		return
	}
	single := []db.Ticket{detail.Ticket}
	s.enrichTickets(ctx, single)
	detail.Ticket = single[0]
	for i := range detail.Approvals {
		if u, err := s.store.GetUserByID(ctx, detail.Approvals[i].ApproverID); err == nil {
			if strings.TrimSpace(u.DisplayName) != "" {
				detail.Approvals[i].ApproverName = u.DisplayName
			} else if strings.TrimSpace(u.Username) != "" {
				detail.Approvals[i].ApproverName = u.Username
			}
		}
	}
}

func (s *Server) handleListTickets(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	limit, offset := parseLimitOffset(r, 50)
	pendingMe := strings.EqualFold(r.URL.Query().Get("pendingMe"), "true") || r.URL.Query().Get("pendingMe") == "1"
	mine := strings.EqualFold(r.URL.Query().Get("mine"), "true") || r.URL.Query().Get("mine") == "1"
	canApproveAll := p.IsSuperAdmin || p.HasCapability("ticket:approve")
	projIDs, err := s.rbac.AccessibleProjectIDs(r.Context(), p)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	stateFilter := r.URL.Query().Get("state")
	applicantFilter := r.URL.Query().Get("applicantId")
	if mine {
		applicantFilter = p.User.ID
	}
	visibleToUserID := ""
	if !canApproveAll {
		visibleToUserID = p.User.ID
	}
	queryProjIDs := projIDs
	if canApproveAll {
		queryProjIDs = nil
	}
	queryLimit := limit
	queryOffset := offset
	if pendingMe {
		if stateFilter != "" && stateFilter != "pending" {
			writeJSON(w, http.StatusOK, map[string]any{"items": []db.Ticket{}})
			return
		}
		if !canApproveAll && len(projIDs) == 0 {
			writeJSON(w, http.StatusOK, map[string]any{"items": []db.Ticket{}})
			return
		}
		stateFilter = "pending"
		queryLimit = 500
		queryOffset = 0
	}
	items, err := s.store.ListTickets(r.Context(), db.TicketFilter{
		ProjectIDs:      queryProjIDs,
		VisibleToUserID: visibleToUserID,
		State:           stateFilter,
		Kind:            r.URL.Query().Get("kind"),
		EnvTier:         r.URL.Query().Get("envTier"),
		ApplicantID:     applicantFilter,
		Limit:           queryLimit,
		Offset:          queryOffset,
	})
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	if pendingMe {
		filtered, err := s.ticket.FilterPendingForUser(r.Context(), items, p.User.ID, p.IsSuperAdmin)
		if err != nil {
			writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
			return
		}
		if offset >= len(filtered) {
			items = []db.Ticket{}
		} else {
			end := offset + limit
			if end > len(filtered) {
				end = len(filtered)
			}
			items = filtered[offset:end]
		}
	}
	s.enrichTickets(r.Context(), items)
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handlePendingTicketCount(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	canApproveAll := p.IsSuperAdmin || p.HasCapability("ticket:approve")
	var projIDs []string
	var err error
	if !canApproveAll {
		projIDs, err = s.rbac.AccessibleProjectIDs(r.Context(), p)
		if err != nil {
			writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
			return
		}
	}
	pendingCount := 0
	if canApproveAll || len(projIDs) > 0 {
		items, err := s.store.ListTickets(r.Context(), db.TicketFilter{
			ProjectIDs: projIDs,
			State:      "pending",
			Limit:      500,
		})
		if err != nil {
			writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
			return
		}
		pending, err := s.ticket.FilterPendingForUser(r.Context(), items, p.User.ID, p.IsSuperAdmin)
		if err != nil {
			writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
			return
		}
		pendingCount = len(pending)
	}
	rejCnt, rejIDs, err := s.computeUserRejectedInfo(r.Context(), p.User.ID)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"count":             pendingCount,
		"pendingCount":      pendingCount,
		"rejectedCount":     rejCnt,
		"rejectedTicketIds": rejIDs,
	})
}

func (s *Server) handleAckTicketNotifications(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		TicketID  string   `json:"ticketId"`
		TicketIDs []string `json:"ticketIds"`
		All       bool     `json:"all"`
	}
	if r.ContentLength != 0 {
		if err := decodeJSON(r, &req); err != nil {
			writeError(w, http.StatusBadRequest, "bad_request", err.Error())
			return
		}
	}
	var targetIDs []string
	if id := strings.TrimSpace(req.TicketID); id != "" {
		targetIDs = append(targetIDs, id)
	}
	for _, id := range req.TicketIDs {
		if trimmed := strings.TrimSpace(id); trimmed != "" {
			targetIDs = append(targetIDs, trimmed)
		}
	}
	acked := 0
	if req.All || len(targetIDs) == 0 {
		n, err := s.store.AckAllRejectedTickets(r.Context(), p.User.ID)
		if err != nil {
			writeError(w, http.StatusInternalServerError, "ack_failed", err.Error())
			return
		}
		acked = n
	} else {
		for _, id := range targetIDs {
			tkt, err := s.store.GetTicketByID(r.Context(), id)
			if err != nil || tkt.ApplicantID != p.User.ID {
				continue
			}
			if err := s.store.AckTicketNotification(r.Context(), p.User.ID, tkt.ID, "rejected"); err == nil {
				acked++
			}
		}
	}
	s.pushUserRejectedCount(r.Context(), p.User.ID)
	rejCnt, rejIDs, err := s.computeUserRejectedInfo(r.Context(), p.User.ID)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"acknowledged":      acked,
		"rejectedCount":     rejCnt,
		"rejectedTicketIds": rejIDs,
	})
}

func (s *Server) handleCreateTicket(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req ticket.SubmitRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	requiredCap := "ticket:submit_sql"
	switch req.TicketKind {
	case "data_export":
		requiredCap = "ticket:submit_export"
	case "perm_grant":
		requiredCap = "ticket:submit_perm"
	}
	if !p.HasCapability(requiredCap) {
		writeError(w, http.StatusForbidden, "forbidden", "当前角色无权提交此类工单")
		return
	}
	if _, ok := s.loadAuthorizedAsset(w, r, req.AssetID, req.Payload.Database, ""); !ok {
		return
	}
	tkt, err := s.ticket.Submit(r.Context(), p.User, req, clientIP(r))
	if err != nil {
		writeError(w, http.StatusBadRequest, "submit_failed", err.Error())
		return
	}
	single := []db.Ticket{tkt}
	s.enrichTickets(r.Context(), single)
	tkt = single[0]
	s.pushTicketEvents(tkt, "created")
	writeJSON(w, http.StatusCreated, map[string]any{"ticket": tkt})
}

func (s *Server) handleGetTicket(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	detail, err := s.ticket.GetDetail(r.Context(), r.PathValue("ticketId"))
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "工单不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	allowed := p.IsSuperAdmin || detail.Ticket.ApplicantID == p.User.ID ||
		p.HasCapability("ticket:approve") || p.HasCapability("ticket:execute")
	if !allowed {
		if projIDs, pErr := s.rbac.AccessibleProjectIDs(r.Context(), p); pErr == nil {
			for _, pid := range projIDs {
				if pid == detail.Ticket.ProjectID {
					allowed = true
					break
				}
			}
		}
	}
	if !allowed {
		writeError(w, http.StatusForbidden, "forbidden", "无权查看该工单详情")
		return
	}
	if detail.Ticket.ApplicantID == p.User.ID && detail.Ticket.TicketState == "rejected" {
		_ = s.store.AckTicketNotification(r.Context(), p.User.ID, detail.Ticket.ID, "rejected")
		s.pushUserRejectedCount(r.Context(), p.User.ID)
	}
	if detail.Ticket.ApplicantID == p.User.ID && detail.Ticket.TicketState == "rejected" {
		_ = s.store.AckTicketNotification(r.Context(), p.User.ID, detail.Ticket.ID, "rejected")
		s.pushUserRejectedCount(r.Context(), p.User.ID)
	}
	if n, mErr := s.store.MarkUserNotificationsReadByRef(r.Context(), p.User.ID, "ticket", detail.Ticket.ID); mErr == nil && n > 0 {
		s.pushUserNotificationCount(r.Context(), p.User.ID)
	}
	s.enrichTicketDetail(r.Context(), &detail)
	writeJSON(w, http.StatusOK, detail)
}

func (s *Server) handleApproveTicket(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req ticket.ApproveRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	ticketID := r.PathValue("ticketId")
	if strings.EqualFold(strings.TrimSpace(req.Decision), "approve") {
		if tkt, gErr := s.store.GetTicketByID(r.Context(), ticketID); gErr == nil && strings.EqualFold(tkt.EnvTier, "prod") {
			if !s.requireSensitiveOpMFA(w, r, actor, "生产工单审批通过") {
				return
			}
		}
	}
	updated, err := s.ticket.Approve(r.Context(), ticketID, actor.User, req, clientIP(r))
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "工单不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusBadRequest, "approve_failed", err.Error())
		return
	}
	eventReason := "approved"
	switch strings.ToLower(strings.TrimSpace(req.Decision)) {
	case "reject":
		eventReason = "rejected"
	case "transfer":
		eventReason = "transferred"
	case "comment":
		eventReason = "commented"
	default:
		if updated.TicketState == "rejected" {
			eventReason = "rejected"
		}
	}
	if detail, dErr := s.ticket.GetDetail(r.Context(), updated.ID); dErr == nil {
		s.enrichTicketDetail(r.Context(), &detail)
		s.pushTicketEvents(detail.Ticket, eventReason)
		writeJSON(w, http.StatusOK, detail)
		return
	}
	single := []db.Ticket{updated}
	s.enrichTickets(r.Context(), single)
	updated = single[0]
	s.pushTicketEvents(updated, eventReason)
	writeJSON(w, http.StatusOK, map[string]any{"ticket": updated})
}

func (s *Server) handleCancelTicket(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req struct {
		Remark string `json:"remark"`
	}
	if r.ContentLength != 0 {
		if err := decodeJSON(r, &req); err != nil {
			writeError(w, http.StatusBadRequest, "bad_request", err.Error())
			return
		}
	}
	updated, err := s.ticket.Cancel(r.Context(), r.PathValue("ticketId"), actor.User, actor.IsSuperAdmin, req.Remark, clientIP(r))
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "工单不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusBadRequest, "cancel_failed", err.Error())
		return
	}
	if detail, dErr := s.ticket.GetDetail(r.Context(), updated.ID); dErr == nil {
		s.enrichTicketDetail(r.Context(), &detail)
		s.pushTicketEvents(detail.Ticket, "cancelled")
		writeJSON(w, http.StatusOK, detail)
		return
	}
	single := []db.Ticket{updated}
	s.enrichTickets(r.Context(), single)
	updated = single[0]
	s.pushTicketEvents(updated, "cancelled")
	writeJSON(w, http.StatusOK, map[string]any{"ticket": updated})
}

func (s *Server) handleCommentTicket(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	ticketID := r.PathValue("ticketId")
	detail, err := s.ticket.GetDetail(r.Context(), ticketID)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "工单不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	allowed := actor.IsSuperAdmin || detail.Ticket.ApplicantID == actor.User.ID ||
		actor.HasCapability("ticket:approve") || actor.HasCapability("ticket:execute")
	if !allowed {
		if projIDs, pErr := s.rbac.AccessibleProjectIDs(r.Context(), actor); pErr == nil {
			for _, pid := range projIDs {
				if pid == detail.Ticket.ProjectID {
					allowed = true
					break
				}
			}
		}
	}
	if !allowed {
		writeError(w, http.StatusForbidden, "forbidden", "无权评论该工单")
		return
	}
	var req struct {
		Remark string `json:"remark"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	updated, err := s.ticket.Comment(r.Context(), ticketID, actor.User, req.Remark, clientIP(r))
	if err != nil {
		writeError(w, http.StatusBadRequest, "comment_failed", err.Error())
		return
	}
	if nextDetail, dErr := s.ticket.GetDetail(r.Context(), updated.ID); dErr == nil {
		s.enrichTicketDetail(r.Context(), &nextDetail)
		s.pushTicketEvents(nextDetail.Ticket, "commented")
		writeJSON(w, http.StatusOK, nextDetail)
		return
	}
	single := []db.Ticket{updated}
	s.enrichTickets(r.Context(), single)
	updated = single[0]
	s.pushTicketEvents(updated, "commented")
	writeJSON(w, http.StatusOK, map[string]any{"ticket": updated})
}

func (s *Server) handleListTicketApprovers(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	activeOnly := true
	users, err := s.store.ListUsers(r.Context(), "", &activeOnly, 500, 0)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	type approverOption struct {
		ID          string `json:"id"`
		Username    string `json:"username"`
		DisplayName string `json:"displayName"`
	}
	out := make([]approverOption, 0)
	for _, u := range users {
		if u.ID == actor.User.ID || !u.IsActive {
			continue
		}
		princ, pErr := s.rbac.LoadPrincipal(r.Context(), u.ID)
		if pErr != nil {
			continue
		}
		if princ.IsSuperAdmin || princ.HasCapability("ticket:approve") {
			out = append(out, approverOption{
				ID:          u.ID,
				Username:    u.Username,
				DisplayName: firstString(u.DisplayName, u.Username),
			})
		}
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": out})
}

func (s *Server) handlePreExecuteDriftCheck(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	rep, err := s.ticket.CheckPreExecuteDrift(r.Context(), r.PathValue("ticketId"), actor.User.ID)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "工单不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusBadRequest, "pre_execute_check_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, rep)
}

func (s *Server) handleExecuteTicket(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var opts ticket.ExecuteOptions
	if r.ContentLength != 0 {
		if err := decodeJSON(r, &opts); err != nil {
			writeError(w, http.StatusBadRequest, "bad_request", err.Error())
			return
		}
	}
	ticketID := r.PathValue("ticketId")
	if tkt, gErr := s.store.GetTicketByID(r.Context(), ticketID); gErr == nil && strings.EqualFold(tkt.EnvTier, "prod") {
		if !s.requireSensitiveOpMFA(w, r, actor, "生产工单执行") {
			return
		}
	}
	executed, err := s.ticket.ExecuteWithOptions(r.Context(), ticketID, actor.User, clientIP(r), opts)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "工单不存在")
		return
	}
	var driftErr *ticket.DriftBlockedError
	if errors.As(err, &driftErr) {
		writeJSON(w, http.StatusConflict, map[string]any{
			"code":    "object_drift_detected",
			"message": driftErr.Error(),
			"error": map[string]any{
				"code":    "object_drift_detected",
				"message": driftErr.Error(),
			},
			"drift": driftErr.Report,
		})
		return
	}
	if err != nil {
		writeError(w, http.StatusBadRequest, "execute_failed", err.Error())
		return
	}
	if detail, dErr := s.ticket.GetDetail(r.Context(), executed.ID); dErr == nil {
		s.enrichTicketDetail(r.Context(), &detail)
		s.pushTicketEvents(detail.Ticket, "executed")
		writeJSON(w, http.StatusOK, detail)
		return
	}
	single := []db.Ticket{executed}
	s.enrichTickets(r.Context(), single)
	executed = single[0]
	s.pushTicketEvents(executed, "executed")
	writeJSON(w, http.StatusOK, map[string]any{"ticket": executed})
}

func (s *Server) handleExportTickets(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	q := r.URL.Query()
	format := strings.ToLower(strings.TrimSpace(q.Get("format")))
	if format != "json" {
		format = "csv"
	}
	projIDs, err := s.rbac.AccessibleProjectIDs(r.Context(), p)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	canApproveAll := p.IsSuperAdmin || p.HasCapability("ticket:approve")
	scope := strings.TrimSpace(q.Get("scope"))
	stateFilter := strings.TrimSpace(q.Get("state"))
	applicantFilter := ""
	if scope == "mine" {
		applicantFilter = p.User.ID
	}
	visibleToUserID := ""
	if !canApproveAll {
		visibleToUserID = p.User.ID
	}
	queryProjIDs := projIDs
	if canApproveAll {
		queryProjIDs = nil
	}
	if scope == "pending_me" {
		stateFilter = "pending"
	}
	items, err := s.store.ListTickets(r.Context(), db.TicketFilter{
		ProjectIDs:      queryProjIDs,
		VisibleToUserID: visibleToUserID,
		State:           stateFilter,
		Kind:            q.Get("kind"),
		EnvTier:         q.Get("envTier"),
		ApplicantID:     applicantFilter,
		Limit:           2000,
		Offset:          0,
	})
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	if scope == "pending_me" {
		items, err = s.ticket.FilterPendingForUser(r.Context(), items, p.User.ID, p.IsSuperAdmin)
		if err != nil {
			writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
			return
		}
	}
	s.enrichTickets(r.Context(), items)

	var fromMs, toMs int64
	if v, err := strconv.ParseInt(q.Get("fromMs"), 10, 64); err == nil {
		fromMs = v
	}
	if v, err := strconv.ParseInt(q.Get("toMs"), 10, 64); err == nil {
		toMs = v
	}
	kw := strings.ToLower(strings.TrimSpace(q.Get("query")))
	filtered := make([]db.Ticket, 0, len(items))
	for _, tk := range items {
		if fromMs > 0 && tk.CreatedMs < fromMs {
			continue
		}
		if toMs > 0 && tk.CreatedMs > toMs {
			continue
		}
		if kw != "" {
			joined := strings.ToLower(tk.TicketNo + " " + tk.Title + " " + tk.ApplicantName + " " + tk.AssetName + " " + string(tk.PayloadJSON))
			if !strings.Contains(joined, kw) {
				continue
			}
		}
		filtered = append(filtered, tk)
	}

	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "ticket", "export_ledger", "low", clientIP(r), map[string]any{
		"format": format,
		"count":  len(filtered),
	})

	if format == "json" {
		w.Header().Set("Content-Type", "application/json; charset=utf-8")
		w.Header().Set("Content-Disposition", `attachment; filename="quesail-tickets-ledger.json"`)
		raw, _ := json.MarshalIndent(map[string]any{
			"exportedAtMs": time.Now().UnixMilli(),
			"total":        len(filtered),
			"items":        filtered,
		}, "", "  ")
		_, _ = w.Write(raw)
		return
	}

	w.Header().Set("Content-Type", "text/csv; charset=utf-8")
	w.Header().Set("Content-Disposition", `attachment; filename="quesail-tickets-ledger.csv"`)
	_, _ = w.Write([]byte("\xEF\xBB\xBF"))
	cw := csv.NewWriter(w)
	_ = cw.Write([]string{"工单编号", "类型", "标题", "环境", "目标资产", "数据库/Schema", "状态", "风险级别", "申请人", "申请时间", "更新时间", "SQL/载荷"})
	for _, tk := range filtered {
		var pl ticket.Payload
		_ = json.Unmarshal(tk.PayloadJSON, &pl)
		dbScope := strings.Trim(strings.Join([]string{pl.Database, pl.Schema}, "."), ".")
		createdStr := ""
		if tk.CreatedMs > 0 {
			createdStr = time.UnixMilli(tk.CreatedMs).Format("2006-01-02 15:04:05")
		}
		updatedStr := ""
		if tk.UpdatedMs > 0 {
			updatedStr = time.UnixMilli(tk.UpdatedMs).Format("2006-01-02 15:04:05")
		}
		_ = cw.Write([]string{
			tk.TicketNo,
			tk.TicketKind,
			tk.Title,
			strings.ToUpper(tk.EnvTier),
			firstString(tk.AssetName, tk.AssetID),
			dbScope,
			tk.TicketState,
			strings.ToUpper(tk.RiskLevel),
			firstString(tk.ApplicantName, tk.ApplicantID),
			createdStr,
			updatedStr,
			pl.SQL,
		})
	}
	cw.Flush()
}

func (s *Server) handleTicketEventsSSE(w http.ResponseWriter, r *http.Request) {
	ticketID := r.PathValue("ticketId")
	if _, err := s.store.GetTicketByID(r.Context(), ticketID); errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "工单不存在")
		return
	}
	flusher, ok := w.(http.Flusher)
	if !ok {
		writeError(w, http.StatusInternalServerError, "sse_unsupported", "当前响应不支持流式推送")
		return
	}
	w.Header().Set("Content-Type", "text/event-stream")
	w.Header().Set("Cache-Control", "no-cache")
	w.Header().Set("Connection", "keep-alive")

	hist, ch, unsub := s.ticket.Broker.Subscribe(ticketID)
	defer unsub()

	sendEv := func(ev ticket.ProgressEvent) {
		fmt.Fprintf(w, "event: %s\ndata: %s\n\n", ev.Event, string(ev.Data))
		flusher.Flush()
	}

	for _, ev := range hist {
		sendEv(ev)
	}
	for {
		select {
		case <-r.Context().Done():
			return
		case ev, open := <-ch:
			if !open {
				return
			}
			sendEv(ev)
			if ev.Event == "completed" || ev.Event == "failed" {
				return
			}
		}
	}
}

func (s *Server) handleRollbackTicket(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req struct {
		Mode string `json:"mode"`
	}
	if r.ContentLength != 0 {
		_ = decodeJSON(r, &req)
	}
	mode := firstString(req.Mode, r.URL.Query().Get("mode"))
	rbTkt, err := s.ticket.CreateRollbackTicketWithMode(r.Context(), r.PathValue("ticketId"), actor.User, clientIP(r), mode)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "原工单不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusBadRequest, "rollback_failed", err.Error())
		return
	}
	single := []db.Ticket{rbTkt}
	s.enrichTickets(r.Context(), single)
	rbTkt = single[0]
	s.pushTicketEvents(rbTkt, "rollback_created")
	writeJSON(w, http.StatusCreated, map[string]any{"ticket": rbTkt})
}

func (s *Server) handlePreviewTicketImpact(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		AssetID     string                  `json:"assetId"`
		Database    string                  `json:"database"`
		Schema      string                  `json:"schema"`
		SQL         string                  `json:"sql"`
		ObjectDiffs []ticket.ObjectDiffItem `json:"objectDiffs,omitempty"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.AssetID) == "" || strings.TrimSpace(req.SQL) == "" {
		writeError(w, http.StatusBadRequest, "missing_fields", "数据源与 SQL 不能为空")
		return
	}
	asset, ok := s.loadAuthorizedAsset(w, r, req.AssetID, req.Database, "")
	if !ok {
		return
	}
	report, err := s.ticket.AnalyzeImpact(r.Context(), p.User.ID, asset, req.Database, req.Schema, req.SQL)
	if err != nil {
		writeError(w, http.StatusBadRequest, "impact_failed", err.Error())
		return
	}
	var objectDiffs []ticket.ObjectDiffItem
	dLower := strings.ToLower(asset.DriverKey)
	if (strings.TrimSpace(asset.AssetKind) == "" || asset.AssetKind == "database") &&
		(strings.Contains(dLower, "redis") || strings.Contains(dLower, "valkey") || strings.Contains(dLower, "mongo") || strings.Contains(dLower, "elastic") || strings.Contains(dLower, "opensearch")) {
		var sec crypto.SecretBlob
		_ = s.vault.DecryptJSON(asset.SecretBlob, &sec)
		objectDiffs = ticket.AnalyzeNoSQLObjectDiffs(r.Context(), asset, sec, req.Database, req.SQL)
	}
	if len(objectDiffs) == 0 && (strings.TrimSpace(asset.AssetKind) == "" || asset.AssetKind == "database") {
		var diffErr error
		objectDiffs, diffErr = s.ticket.AnalyzeObjectDiffs(r.Context(), p.User.ID, asset, req.Database, req.Schema, req.SQL, req.ObjectDiffs)
		if diffErr != nil {
			writeError(w, http.StatusBadRequest, "object_diff_failed", diffErr.Error())
			return
		}
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"impact":      report,
		"objectDiffs": objectDiffs,
	})
}

func (s *Server) handleRefreshTicketImpact(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	ticketID := r.PathValue("ticketId")
	tkt, err := s.store.GetTicketByID(r.Context(), ticketID)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "工单不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	var payload ticket.Payload
	_ = json.Unmarshal(tkt.PayloadJSON, &payload)
	if _, ok := s.loadAuthorizedAsset(w, r, tkt.AssetID, payload.Database, ""); !ok {
		return
	}
	updated, report, err := s.ticket.RefreshImpact(r.Context(), ticketID, p.User.ID)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "工单不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusBadRequest, "impact_refresh_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"ticket": updated, "impact": report})
}
