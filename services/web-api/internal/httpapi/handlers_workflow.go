package httpapi

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"strings"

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
	updated, err := s.ticket.Approve(r.Context(), r.PathValue("ticketId"), actor.User, req, clientIP(r))
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "工单不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusBadRequest, "approve_failed", err.Error())
		return
	}
	eventReason := "approved"
	if updated.TicketState == "rejected" || req.Decision == "reject" {
		eventReason = "rejected"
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

func (s *Server) handleExecuteTicket(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	executed, err := s.ticket.Execute(r.Context(), r.PathValue("ticketId"), actor.User, clientIP(r))
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "工单不存在")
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
	rbTkt, err := s.ticket.CreateRollbackTicket(r.Context(), r.PathValue("ticketId"), actor.User, clientIP(r))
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
	if strings.TrimSpace(asset.AssetKind) == "" || asset.AssetKind == "database" {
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
