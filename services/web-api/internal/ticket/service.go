// Package ticket implements the governance ticket lifecycle, approval progression,
// isolated worker execution with SSE streaming, and linked rollback ticket generation.
package ticket

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/audit"
	"github.com/quesail/quesail/services/web-api/internal/crypto"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/drivers"
	"github.com/quesail/quesail/services/web-api/internal/worker"
	"github.com/quesail/quesail/services/web-api/internal/workflow"
)

// Payload captures structured request details for sql_change, data_export, and perm_grant tickets.
type Payload struct {
	SQL            string         `json:"sql,omitempty"`
	Database       string         `json:"database,omitempty"`
	Schema         string         `json:"schema,omitempty"`
	Impact         *ImpactReport  `json:"impact,omitempty"`
	ExportFormat   string         `json:"exportFormat,omitempty"`
	ExportMaxRows  int            `json:"exportMaxRows,omitempty"`
	PermScope      db.MemberScope `json:"permScope,omitempty"`
	ExpireHours    int            `json:"expireHours,omitempty"`
	ParentTicketID string         `json:"parentTicketId,omitempty"`
}

// SubmitRequest defines the payload for POST /api/v1/tickets.
type SubmitRequest struct {
	TicketKind    string  `json:"ticketKind"` // sql_change | data_export | perm_grant
	ProjectID     string  `json:"projectId"`
	AssetID       string  `json:"assetId"`
	Title         string  `json:"title"`
	WorkflowTplID string  `json:"workflowTplId,omitempty"`
	Payload       Payload `json:"payload"`
	SchedExecMs   int64   `json:"schedExecMs,omitempty"`
}

// ApproveRequest defines the payload for POST /api/v1/tickets/{ticketId}/approve.
type ApproveRequest struct {
	Decision string `json:"decision"` // approve | reject | transfer | comment
	Remark   string `json:"remark"`
	TargetID string `json:"targetUserId,omitempty"`
}

// TicketDetail bundles the ticket, immutable workflow version graph, and approval timeline.
type TicketDetail struct {
	Ticket          db.Ticket            `json:"ticket"`
	WorkflowVersion db.WorkflowVersion   `json:"workflowVersion"`
	Approvals       []db.TicketApproval  `json:"approvals"`
}

// ExecStatementLog records the execution outcome of one statement.
type ExecStatementLog struct {
	Index        int    `json:"index"`
	SQLPreview   string `json:"sqlPreview"`
	AffectedRows int64  `json:"affectedRows"`
	ElapsedMs    int64  `json:"elapsedMs"`
	Status       string `json:"status"` // succeeded | failed
	Error        string `json:"error,omitempty"`
}

// Service orchestrates ticket submission, approval routing, isolated execution, and rollback.
type Service struct {
	store      *db.Store
	vault      *crypto.Vault
	worker     worker.Client
	audit      *audit.Service
	driversDir string
	Broker     *SSEBroker
}

// SetDriversDir configures the directory searched for uploaded/managed JDBC JARs.
func (s *Service) SetDriversDir(dir string) {
	s.driversDir = dir
}

// NewService constructs a ticket Service.
func NewService(store *db.Store, vault *crypto.Vault, workerClient worker.Client, auditSvc *audit.Service) *Service {
	return &Service{
		store:  store,
		vault:  vault,
		worker: workerClient,
		audit:  auditSvc,
		Broker: NewSSEBroker(),
	}
}

// Submit creates a new ticket, evaluates SQL policy & rollback plan via worker,
// and pins the immutable workflow_ver snapshot.
func (s *Service) Submit(ctx context.Context, applicant db.User, req SubmitRequest, clientIP string) (db.Ticket, error) {
	if req.Title == "" {
		return db.Ticket{}, errors.New("工单标题不能为空")
	}
	kind := strings.ToLower(strings.TrimSpace(req.TicketKind))
	if kind != "sql_change" && kind != "data_export" && kind != "perm_grant" {
		return db.Ticket{}, fmt.Errorf("不支持的工单类型: %s", req.TicketKind)
	}
	asset, err := s.store.GetAssetByID(ctx, req.AssetID)
	if err != nil {
		return db.Ticket{}, err
	}
	if req.ProjectID == "" {
		req.ProjectID = asset.ProjectID
	}

	wfVer, err := s.resolvePublishedWorkflow(ctx, req.WorkflowTplID, req.ProjectID, applicant.ID)
	if err != nil {
		return db.Ticket{}, err
	}
	graph, err := workflow.ParseGraph(wfVer.GraphJSON)
	if err != nil {
		return db.Ticket{}, fmt.Errorf("parse bound workflow graph: %w", err)
	}

	req.Payload.Database = firstNonEmpty(strings.TrimSpace(req.Payload.Database), asset.DBName)
	req.Payload.Schema = strings.TrimSpace(req.Payload.Schema)

	var policyRaw json.RawMessage
	var rollbackSQL string
	riskLevel := "low"
	hasDDL := false
	stmtCount := 0

	if (kind == "sql_change" || kind == "data_export") && strings.TrimSpace(req.Payload.SQL) != "" {
		stmts := splitSQLStatements(req.Payload.SQL)
		stmtCount = len(stmts)
		hasDDL = containsDDL(req.Payload.SQL)

		var ruleSet json.RawMessage
		if envPol, err := s.store.GetEnvPolicy(ctx, asset.EnvTier); err == nil {
			var parsed struct {
				SQLRuleSet json.RawMessage `json:"sqlRuleSet"`
			}
			if json.Unmarshal(envPol.PolicyJSON, &parsed) == nil && len(parsed.SQLRuleSet) > 0 {
				ruleSet = parsed.SQLRuleSet
			}
		}

		polRes, err := s.worker.PolicyCheck(ctx, worker.PolicyCheckParams{
			Driver:      asset.DriverKey,
			Environment: asset.EnvTier,
			SQL:         req.Payload.SQL,
			RuleSet:     ruleSet,
		})
		if err != nil {
			return db.Ticket{}, fmt.Errorf("policy check failed: %w", err)
		}
		policyRaw, _ = json.Marshal(polRes)
		switch polRes.EffectiveAction {
		case "block":
			riskLevel = "high"
		case "require_rollback_plan", "requireRollbackPlan":
			riskLevel = "high"
		case "warn":
			riskLevel = "medium"
		}
		if hasDDL && asset.EnvTier == "prod" {
			riskLevel = "high"
		}

		if impact, impErr := s.AnalyzeImpact(ctx, applicant.ID, asset, req.Payload.Database, req.Payload.Schema, req.Payload.SQL); impErr == nil && impact != nil {
			req.Payload.Impact = impact
			if impact.TotalAffectedRows >= 1000 {
				riskLevel = "high"
			}
			for _, st := range impact.Statements {
				if (st.Kind == "delete" || st.Kind == "update" || st.Kind == "truncate") && !st.HasWhereClause {
					riskLevel = "high"
				}
				if asset.EnvTier == "prod" {
					for _, rel := range st.RelatedImpacts {
						if rel.RelationKind == "fk_child_cascade" {
							riskLevel = "high"
						}
					}
				}
			}
		}

		if kind == "sql_change" {
			rbPlan, err := s.worker.RollbackPlan(ctx, worker.RollbackPlanParams{
				Driver: asset.DriverKey,
				Schema: firstNonEmpty(req.Payload.Schema, req.Payload.Database),
				SQL:    req.Payload.SQL,
			})
			if err == nil && rbPlan.Supported {
				rollbackSQL = rbPlan.RollbackSQL
			}
		}
	} else if kind == "perm_grant" && asset.EnvTier == "prod" {
		riskLevel = "medium"
	}

	step := workflow.AdvanceFromStart(graph, workflow.EvalContext{
		EnvTier:        asset.EnvTier,
		TicketKind:     kind,
		RiskLevel:      riskLevel,
		HasDDL:         hasDDL,
		StatementCount: stmtCount,
	})

	payloadRaw, _ := json.Marshal(req.Payload)
	tkt, err := s.store.CreateTicket(ctx, db.Ticket{
		TicketKind:    kind,
		ProjectID:     req.ProjectID,
		AssetID:       asset.ID,
		EnvTier:       asset.EnvTier,
		ApplicantID:   applicant.ID,
		WorkflowVerID: wfVer.ID,
		CurNodeID:     step.CurrentNodeID,
		TicketState:   step.WaitingState,
		RiskLevel:     riskLevel,
		Title:         req.Title,
		PayloadJSON:   payloadRaw,
		PolicyJSON:    policyRaw,
		RollbackSQL:   rollbackSQL,
		SchedExecMs:   req.SchedExecMs,
	})
	if err != nil {
		return db.Ticket{}, err
	}
	_ = s.audit.Record(ctx, applicant.ID, applicant.Username, asset.ID, asset.EnvTier, "ticket", "submit", riskLevel, clientIP, map[string]any{
		"ticketId": tkt.ID,
		"ticketNo": tkt.TicketNo,
		"kind":     tkt.TicketKind,
	})
	return tkt, nil
}

func (s *Service) resolvePublishedWorkflow(ctx context.Context, tplID, projectID, userID string) (db.WorkflowVersion, error) {
	if tplID != "" {
		tpl, err := s.store.GetWorkflowTemplate(ctx, tplID)
		if err != nil {
			return db.WorkflowVersion{}, err
		}
		if tpl.ActiveVerID == "" {
			return db.WorkflowVersion{}, errors.New("所选审批流模板尚未发布版本")
		}
		return s.store.GetWorkflowVersion(ctx, tpl.ActiveVerID)
	}

	tpls, err := s.store.ListWorkflowTemplates(ctx)
	if err != nil {
		return db.WorkflowVersion{}, err
	}
	for _, t := range tpls {
		if t.IsEnabled && t.ActiveVerID != "" && (t.ProjectID == "" || t.ProjectID == projectID) {
			return s.store.GetWorkflowVersion(ctx, t.ActiveVerID)
		}
	}

	// Auto-create a default enterprise approval workflow if none is published yet.
	defaultGraph := workflow.Graph{
		Nodes: []workflow.Node{
			{ID: "start-1", Type: workflow.NodeStart, Data: workflow.NodeData{Label: "工单发起"}},
			{ID: "appr-1", Type: workflow.NodeApproval, Data: workflow.NodeData{Label: "DBA 审批", Mode: workflow.ApprovalSingle, AssigneeRoles: []string{"dba", "reviewer"}}},
			{ID: "exec-1", Type: workflow.NodeExecute, Data: workflow.NodeData{Label: "执行节点", ExecMode: "manual"}},
			{ID: "end-1", Type: workflow.NodeEnd, Data: workflow.NodeData{Label: "结束"}},
		},
		Edges: []workflow.Edge{
			{ID: "e1", Source: "start-1", Target: "appr-1"},
			{ID: "e2", Source: "appr-1", Target: "exec-1"},
			{ID: "e3", Source: "exec-1", Target: "end-1"},
		},
	}
	rawGraph, _ := json.Marshal(defaultGraph)
	tpl, _, err := s.store.SaveWorkflowDraft(ctx, db.WorkflowTemplate{
		TplName:   "默认工单审批流",
		IsEnabled: true,
	}, rawGraph, userID)
	if err != nil {
		return db.WorkflowVersion{}, err
	}
	return s.store.PublishWorkflowVersion(ctx, tpl.ID, rawGraph, userID)
}

// RefreshImpact re-runs read-only impact analysis for a ticket and persists the updated payload.
func (s *Service) RefreshImpact(ctx context.Context, ticketID, actorUserID string) (db.Ticket, *ImpactReport, error) {
	tkt, err := s.store.GetTicketByID(ctx, ticketID)
	if err != nil {
		return db.Ticket{}, nil, err
	}
	var payload Payload
	_ = json.Unmarshal(tkt.PayloadJSON, &payload)
	if strings.TrimSpace(payload.SQL) == "" {
		return tkt, nil, errors.New("该工单未包含可分析的 SQL 语句")
	}
	asset, err := s.store.GetAssetByID(ctx, tkt.AssetID)
	if err != nil {
		return db.Ticket{}, nil, err
	}
	payload.Database = firstNonEmpty(strings.TrimSpace(payload.Database), asset.DBName)
	payload.Schema = strings.TrimSpace(payload.Schema)
	impact, err := s.AnalyzeImpact(ctx, actorUserID, asset, payload.Database, payload.Schema, payload.SQL)
	if err != nil {
		return db.Ticket{}, nil, err
	}
	payload.Impact = impact
	payloadRaw, err := json.Marshal(payload)
	if err != nil {
		return db.Ticket{}, nil, err
	}
	if err := s.store.UpdateTicketPayload(ctx, tkt.ID, payloadRaw); err != nil {
		return db.Ticket{}, nil, err
	}
	updated, err := s.store.GetTicketByID(ctx, tkt.ID)
	if err != nil {
		return db.Ticket{}, nil, err
	}
	return updated, impact, nil
}

// GetDetail returns ticket metadata, its pinned workflow version, and approval timeline.
func (s *Service) GetDetail(ctx context.Context, ticketID string) (TicketDetail, error) {
	tkt, err := s.store.GetTicketByID(ctx, ticketID)
	if err != nil {
		return TicketDetail{}, err
	}
	ver, err := s.store.GetWorkflowVersion(ctx, tkt.WorkflowVerID)
	if err != nil {
		return TicketDetail{}, err
	}
	approvals, err := s.store.ListTicketApprovals(ctx, ticketID)
	if err != nil {
		return TicketDetail{}, err
	}
	return TicketDetail{
		Ticket:          tkt,
		WorkflowVersion: ver,
		Approvals:       approvals,
	}, nil
}

// Approve processes approve/reject/transfer/comment on the current approval node.
func (s *Service) Approve(ctx context.Context, ticketID string, actor db.User, req ApproveRequest, clientIP string) (db.Ticket, error) {
	decision := strings.ToLower(strings.TrimSpace(req.Decision))
	if decision != "approve" && decision != "reject" && decision != "transfer" && decision != "comment" {
		return db.Ticket{}, fmt.Errorf("无效审批动作: %s", req.Decision)
	}
	tkt, err := s.store.GetTicketByID(ctx, ticketID)
	if err != nil {
		return db.Ticket{}, err
	}
	if decision != "comment" && tkt.TicketState != "pending" {
		return db.Ticket{}, fmt.Errorf("工单当前状态为 %s，无法执行审批动作", tkt.TicketState)
	}

	if _, err := s.store.AddTicketApproval(ctx, db.TicketApproval{
		TicketID:   tkt.ID,
		NodeID:     tkt.CurNodeID,
		ApproverID: actor.ID,
		Decision:   decision,
		Remark:     req.Remark,
	}); err != nil {
		return db.Ticket{}, err
	}

	_ = s.audit.Record(ctx, actor.ID, actor.Username, tkt.AssetID, tkt.EnvTier, "ticket", "approve_"+decision, tkt.RiskLevel, clientIP, map[string]any{
		"ticketId": tkt.ID,
		"nodeId":   tkt.CurNodeID,
		"remark":   req.Remark,
	})

	if decision == "comment" || decision == "transfer" {
		return s.store.GetTicketByID(ctx, tkt.ID)
	}
	if decision == "reject" {
		if err := s.store.UpdateTicketState(ctx, tkt.ID, tkt.CurNodeID, "rejected", tkt.ExecLogJSON); err != nil {
			return db.Ticket{}, err
		}
		return s.store.GetTicketByID(ctx, tkt.ID)
	}

	// decision == "approve": check node mode (single | any | all).
	ver, err := s.store.GetWorkflowVersion(ctx, tkt.WorkflowVerID)
	if err != nil {
		return db.Ticket{}, err
	}
	graph, err := workflow.ParseGraph(ver.GraphJSON)
	if err != nil {
		return db.Ticket{}, err
	}
	node, ok := workflow.FindNode(graph, tkt.CurNodeID)
	if !ok {
		return db.Ticket{}, errors.New("当前工单节点不存在于绑定审批流快照中")
	}

	mode := strings.ToLower(strings.TrimSpace(node.Data.Mode))
	if mode == "" {
		mode = workflow.ApprovalSingle
	}
	if mode == workflow.ApprovalAll {
		requiredApprovers, err := s.resolveNodeApprovers(ctx, node, tkt.ProjectID)
		if err != nil {
			return db.Ticket{}, err
		}
		approvals, err := s.store.ListTicketApprovals(ctx, tkt.ID)
		if err != nil {
			return db.Ticket{}, err
		}
		approvedSet := map[string]bool{}
		for _, a := range approvals {
			if a.NodeID == tkt.CurNodeID && a.Decision == "approve" {
				approvedSet[a.ApproverID] = true
			}
		}
		allSatisfied := len(requiredApprovers) > 0
		for _, reqUID := range requiredApprovers {
			if !approvedSet[reqUID] {
				allSatisfied = false
				break
			}
		}
		if !allSatisfied {
			return s.store.GetTicketByID(ctx, tkt.ID)
		}
	}

	var payload Payload
	_ = json.Unmarshal(tkt.PayloadJSON, &payload)
	nextStep := workflow.AdvanceAfterNode(graph, tkt.CurNodeID, workflow.EvalContext{
		EnvTier:        tkt.EnvTier,
		TicketKind:     tkt.TicketKind,
		RiskLevel:      tkt.RiskLevel,
		HasDDL:         containsDDL(payload.SQL),
		StatementCount: len(splitSQLStatements(payload.SQL)),
	})
	if err := s.store.UpdateTicketState(ctx, tkt.ID, nextStep.CurrentNodeID, nextStep.WaitingState, tkt.ExecLogJSON); err != nil {
		return db.Ticket{}, err
	}
	return s.store.GetTicketByID(ctx, tkt.ID)
}

func (s *Service) resolveNodeApprovers(ctx context.Context, node workflow.Node, projectID string) ([]string, error) {
	seen := map[string]bool{}
	var out []string
	add := func(uid string) {
		if uid != "" && !seen[uid] {
			seen[uid] = true
			out = append(out, uid)
		}
	}
	for _, uid := range node.Data.AssigneeUsers {
		add(uid)
	}
	for _, roleCode := range node.Data.AssigneeRoles {
		ids, err := s.store.ListUserIDsByRoleCode(ctx, roleCode, projectID)
		if err != nil {
			return nil, err
		}
		for _, id := range ids {
			add(id)
		}
	}
	if node.Data.ProjectOwner {
		owners, err := s.store.ListProjectOwners(ctx, projectID)
		if err != nil {
			return nil, err
		}
		for _, id := range owners {
			add(id)
		}
	}
	return out, nil
}

// FilterPendingForUser filters tickets to those currently waiting for approval by userID.
func (s *Service) FilterPendingForUser(ctx context.Context, tickets []db.Ticket, userID string, isSuperAdmin bool) ([]db.Ticket, error) {
	if userID == "" {
		return nil, nil
	}
	graphCache := make(map[string]workflow.Graph)
	out := make([]db.Ticket, 0)
	for _, tkt := range tickets {
		if tkt.TicketState != "pending" || tkt.CurNodeID == "" || tkt.WorkflowVerID == "" {
			continue
		}
		graph, ok := graphCache[tkt.WorkflowVerID]
		if !ok {
			ver, err := s.store.GetWorkflowVersion(ctx, tkt.WorkflowVerID)
			if err != nil {
				continue
			}
			parsed, err := workflow.ParseGraph(ver.GraphJSON)
			if err != nil {
				continue
			}
			graph = parsed
			graphCache[tkt.WorkflowVerID] = graph
		}
		node, ok := workflow.FindNode(graph, tkt.CurNodeID)
		if !ok || node.Type != workflow.NodeApproval {
			continue
		}
		approvals, err := s.store.ListTicketApprovals(ctx, tkt.ID)
		if err != nil {
			return nil, err
		}
		alreadyApproved := false
		for _, a := range approvals {
			if a.NodeID == tkt.CurNodeID && a.ApproverID == userID && a.Decision == "approve" {
				alreadyApproved = true
				break
			}
		}
		if alreadyApproved {
			continue
		}
		if isSuperAdmin {
			out = append(out, tkt)
			continue
		}
		approvers, err := s.resolveNodeApprovers(ctx, node, tkt.ProjectID)
		if err != nil {
			return nil, err
		}
		assigned := false
		for _, uid := range approvers {
			if uid == userID {
				assigned = true
				break
			}
		}
		if assigned {
			out = append(out, tkt)
		}
	}
	return out, nil
}

// Execute runs an approved ticket via an isolated non-pooled C++ worker connection (ticketExec: true)
// and streams live statement progress events to Broker.
func (s *Service) Execute(ctx context.Context, ticketID string, executor db.User, clientIP string) (db.Ticket, error) {
	tkt, err := s.store.GetTicketByID(ctx, ticketID)
	if err != nil {
		return db.Ticket{}, err
	}
	if tkt.TicketState != "approved" {
		return db.Ticket{}, fmt.Errorf("仅已审批通过的工单可执行（当前状态 %s）", tkt.TicketState)
	}
	if err := s.store.UpdateTicketState(ctx, tkt.ID, tkt.CurNodeID, "executing", tkt.ExecLogJSON); err != nil {
		return db.Ticket{}, err
	}

	var payload Payload
	_ = json.Unmarshal(tkt.PayloadJSON, &payload)

	switch tkt.TicketKind {
	case "perm_grant":
		expireMs := int64(0)
		if payload.ExpireHours > 0 {
			expireMs = time.Now().Add(time.Duration(payload.ExpireHours) * time.Hour).UnixMilli()
		}
		_, err := s.store.UpsertProjectMember(ctx, db.ProjectMember{
			ProjectID: tkt.ProjectID,
			UserID:    tkt.ApplicantID,
			Scope:     payload.PermScope,
			ExpireMs:  expireMs,
		})
		if err != nil {
			_ = s.store.UpdateTicketState(ctx, tkt.ID, tkt.CurNodeID, "failed", json.RawMessage(`{"error":"grant failed"}`))
			s.Broker.Publish(tkt.ID, "failed", map[string]any{"error": err.Error()})
			return db.Ticket{}, err
		}
		logRaw, _ := json.Marshal(map[string]any{"granted": true, "expireMs": expireMs})
		_ = s.store.UpdateTicketState(ctx, tkt.ID, tkt.CurNodeID, "succeeded", logRaw)
		s.Broker.Publish(tkt.ID, "completed", map[string]any{"ticketState": "succeeded"})
	default:
		asset, err := s.store.GetAssetByID(ctx, tkt.AssetID)
		if err != nil {
			_ = s.store.UpdateTicketState(ctx, tkt.ID, tkt.CurNodeID, "failed", nil)
			return db.Ticket{}, err
		}
		var sec crypto.SecretBlob
		if asset.SecretBlob != "" {
			if err := s.vault.DecryptJSON(asset.SecretBlob, &sec); err != nil {
				_ = s.store.UpdateTicketState(ctx, tkt.ID, tkt.CurNodeID, "failed", nil)
				return db.Ticket{}, err
			}
		}
		prof := worker.Profile{
			ConnectionID: asset.ID,
			Driver:       asset.DriverKey,
			Host:         asset.Host,
			Port:         asset.Port,
			Database:     firstNonEmpty(payload.Database, asset.DBName),
			User:         asset.Username,
			Password:     sec.Password,
			Environment:  asset.EnvTier,
			ReadOnly:     tkt.TicketKind == "data_export",
			Options:      drivers.ApplyInstalledJarOption(s.driversDir, asset.DriverKey, sec.Options),
		}

		searchPathPrefix := ""
		if !prof.ReadOnly && strings.TrimSpace(payload.Schema) != "" && isPostgresFamily(asset.DriverKey) {
			searchPathPrefix = "SET search_path TO " + quotePgIdent(payload.Schema) + ", public;\n"
		}

		stmts := splitSQLStatements(payload.SQL)
		if len(stmts) == 0 {
			stmts = []string{payload.SQL}
		}
		var logs []ExecStatementLog
		failed := false
		for idx, stmt := range stmts {
			preview := stmt
			if len(preview) > 160 {
				preview = preview[:160]
			}
			s.Broker.Publish(tkt.ID, "statement_start", map[string]any{
				"index":      idx,
				"total":      len(stmts),
				"sqlPreview": preview,
			})
			maxRows := 100
			if tkt.TicketKind == "data_export" {
				maxRows = payload.ExportMaxRows
				if maxRows <= 0 {
					maxRows = 10000
				}
			}
			execSQL := searchPathPrefix + stmt
			res, qErr := s.worker.Query(ctx, worker.QueryParams{
				RequestID:    db.NewUUIDv7(),
				TenantUserID: executor.ID,
				Profile:      prof,
				Database:     prof.Database,
				SQL:          execSQL,
				TicketExec:   true, // Mandatory isolated non-pooled short connection
				Limits:       worker.QueryLimits{MaxRows: maxRows, MaxBytes: 16 * 1024 * 1024, MaxCellBytes: 65536},
			})
			entry := ExecStatementLog{
				Index:        idx,
				SQLPreview:   preview,
				AffectedRows: res.AffectedRows,
				ElapsedMs:    res.ElapsedMs,
				Status:       "succeeded",
			}
			if qErr != nil || res.Error != "" {
				failed = true
				entry.Status = "failed"
				if qErr != nil {
					entry.Error = qErr.Error()
				} else {
					entry.Error = res.Error
				}
			}
			logs = append(logs, entry)
			s.Broker.Publish(tkt.ID, "statement_done", entry)
			if failed {
				break
			}
		}

		finalState := "succeeded"
		if failed {
			finalState = "failed"
			s.Broker.Publish(tkt.ID, "failed", map[string]any{"ticketState": "failed", "logs": logs})
		} else {
			s.Broker.Publish(tkt.ID, "completed", map[string]any{"ticketState": "succeeded", "logs": logs})
		}
		logRaw, _ := json.Marshal(logs)
		_ = s.store.UpdateTicketState(ctx, tkt.ID, tkt.CurNodeID, finalState, logRaw)
	}

	_ = s.audit.Record(ctx, executor.ID, executor.Username, tkt.AssetID, tkt.EnvTier, "ticket", "execute", tkt.RiskLevel, clientIP, map[string]any{
		"ticketId": tkt.ID,
		"ticketNo": tkt.TicketNo,
	})
	return s.store.GetTicketByID(ctx, tkt.ID)
}

// CreateRollbackTicket creates a linked sql_change ticket pre-filled with the original ticket's rollback_sql.
func (s *Service) CreateRollbackTicket(ctx context.Context, ticketID string, applicant db.User, clientIP string) (db.Ticket, error) {
	orig, err := s.store.GetTicketByID(ctx, ticketID)
	if err != nil {
		return db.Ticket{}, err
	}
	if strings.TrimSpace(orig.RollbackSQL) == "" {
		return db.Ticket{}, errors.New("原工单未生成可用的回滚 SQL")
	}
	var origPayload Payload
	_ = json.Unmarshal(orig.PayloadJSON, &origPayload)

	return s.Submit(ctx, applicant, SubmitRequest{
		TicketKind: "sql_change",
		ProjectID:  orig.ProjectID,
		AssetID:    orig.AssetID,
		Title:      "回滚工单: " + orig.TicketNo + " - " + orig.Title,
		Payload: Payload{
			SQL:            orig.RollbackSQL,
			Database:       origPayload.Database,
			Schema:         origPayload.Schema,
			ParentTicketID: orig.ID,
		},
	}, clientIP)
}

func firstNonEmpty(a, b string) string {
	if a != "" {
		return a
	}
	return b
}

func containsDDL(sqlText string) bool {
	up := strings.ToUpper(sqlText)
	for _, kw := range []string{"CREATE ", "ALTER ", "DROP ", "TRUNCATE ", "RENAME "} {
		if strings.Contains(up, kw) {
			return true
		}
	}
	return false
}

func splitSQLStatements(sqlText string) []string {
	var out []string
	var cur strings.Builder
	inSingle, inDouble := false, false
	for i := 0; i < len(sqlText); i++ {
		ch := sqlText[i]
		if ch == '\'' && !inDouble {
			inSingle = !inSingle
		} else if ch == '"' && !inSingle {
			inDouble = !inDouble
		} else if ch == ';' && !inSingle && !inDouble {
			if s := strings.TrimSpace(cur.String()); s != "" {
				out = append(out, s)
			}
			cur.Reset()
			continue
		}
		cur.WriteByte(ch)
	}
	if s := strings.TrimSpace(cur.String()); s != "" {
		out = append(out, s)
	}
	return out
}
