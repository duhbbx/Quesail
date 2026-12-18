// Package ticket implements the governance ticket lifecycle, approval progression,
// isolated worker execution with SSE streaming, and linked rollback ticket generation.
package ticket

import (
	"bytes"
	"context"
	"crypto/tls"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/audit"
	"github.com/quesail/quesail/services/web-api/internal/crypto"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/drivers"
	"github.com/quesail/quesail/services/web-api/internal/worker"
	"github.com/quesail/quesail/services/web-api/internal/workflow"
)

// Payload captures structured request details for ddl_change, dml_change, sql_change, data_export, and perm_grant tickets.
type Payload struct {
	SQL                  string            `json:"sql,omitempty"`
	Database             string            `json:"database,omitempty"`
	Schema               string            `json:"schema,omitempty"`
	Reason               string            `json:"reason,omitempty"`
	Impact               *ImpactReport     `json:"impact,omitempty"`
	ObjectDiffs          []ObjectDiffItem  `json:"objectDiffs,omitempty"`
	ExportFormat         string            `json:"exportFormat,omitempty"`
	ExportMaxRows        int               `json:"exportMaxRows,omitempty"`
	PermScope            db.MemberScope    `json:"permScope,omitempty"`
	ExpireHours          int               `json:"expireHours,omitempty"`
	ParentTicketID       string            `json:"parentTicketId,omitempty"`
	ParentTicketNo       string            `json:"parentTicketNo,omitempty"`
	RevisionNo           int               `json:"revisionNo,omitempty"`
	TransferredApprovers map[string]string `json:"transferredApprovers,omitempty"`
	PostCheck            *PostCheckReport  `json:"postCheck,omitempty"`
	SlaNotifiedAtMs      int64             `json:"slaNotifiedAtMs,omitempty"`
}

// SubmitRequest defines the payload for POST /api/v1/tickets.
type SubmitRequest struct {
	TicketKind    string  `json:"ticketKind"` // ddl_change | dml_change | sql_change | data_export | perm_grant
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
	store              *db.Store
	vault              *crypto.Vault
	worker             worker.Client
	audit              *audit.Service
	driversDir         string
	delegationResolver func(ctx context.Context, userIDs []string) []string
	Broker             *SSEBroker
}

// SetDelegationResolver registers a callback returning active out-of-office delegate user IDs for the given approvers.
func (s *Service) SetDelegationResolver(fn func(ctx context.Context, userIDs []string) []string) {
	s.delegationResolver = fn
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
	if !isChangeTicketKind(kind) && kind != "data_export" && kind != "perm_grant" {
		return db.Ticket{}, fmt.Errorf("不支持的工单类型: %s", req.TicketKind)
	}
	asset, err := s.store.GetAssetByID(ctx, req.AssetID)
	if err != nil {
		return db.Ticket{}, err
	}
	if req.ProjectID == "" {
		req.ProjectID = asset.ProjectID
	}

	wfVer, err := s.resolvePublishedWorkflow(ctx, req.WorkflowTplID, req.ProjectID, asset.EnvTier, kind, applicant.ID)
	if err != nil {
		return db.Ticket{}, err
	}
	graph, err := workflow.ParseGraph(wfVer.GraphJSON)
	if err != nil {
		return db.Ticket{}, fmt.Errorf("parse bound workflow graph: %w", err)
	}

	req.Payload.Database = firstNonEmpty(strings.TrimSpace(req.Payload.Database), asset.DBName)
	req.Payload.Schema = strings.TrimSpace(req.Payload.Schema)
	if parentID := strings.TrimSpace(req.Payload.ParentTicketID); parentID != "" {
		if parent, pErr := s.store.GetTicketByID(ctx, parentID); pErr == nil {
			req.Payload.ParentTicketNo = parent.TicketNo
			var parentPayload Payload
			_ = json.Unmarshal(parent.PayloadJSON, &parentPayload)
			baseRev := parentPayload.RevisionNo
			if baseRev < 1 {
				baseRev = 1
			}
			req.Payload.RevisionNo = baseRev + 1
			if parent.ApplicantID == applicant.ID && parent.TicketState == "rejected" {
				_ = s.store.AckTicketNotification(ctx, applicant.ID, parent.ID, "rejected")
			}
		}
	}

	var policyRaw json.RawMessage
	var rollbackSQL string
	riskLevel := "low"
	hasDDL := kind == "ddl_change"
	stmtCount := 0

	if (isChangeTicketKind(kind) || kind == "data_export") && strings.TrimSpace(req.Payload.SQL) != "" {
		if isNonSQLDriver(asset.DriverKey) {
			stmtCount = 1
			if asset.EnvTier == "prod" {
				riskLevel = "high"
			} else {
				riskLevel = "medium"
			}
			var sec crypto.SecretBlob
			_ = s.vault.DecryptJSON(asset.SecretBlob, &sec)
			if noSqlDiffs := AnalyzeNoSQLObjectDiffs(ctx, asset, sec, req.Payload.Database, req.Payload.SQL); len(noSqlDiffs) > 0 {
				req.Payload.ObjectDiffs = noSqlDiffs
				for _, d := range noSqlDiffs {
					if d.HasBreakingChange && asset.EnvTier == "prod" {
						riskLevel = "high"
						break
					}
				}
			}
			policyRaw = json.RawMessage(`{"effectiveAction":"allow","violations":[],"summary":"非 SQL 多模变更工单，按审批流执行"}`)
		} else {
			stmts := splitSQLStatements(req.Payload.SQL)
			stmtCount = len(stmts)
			hasDDL = hasDDL || containsDDL(req.Payload.SQL)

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

			if isChangeTicketKind(kind) {
				diffs, diffErr := s.AnalyzeObjectDiffs(ctx, applicant.ID, asset, req.Payload.Database, req.Payload.Schema, req.Payload.SQL, req.Payload.ObjectDiffs)
				if diffErr != nil {
					return db.Ticket{}, diffErr
				}
				if len(diffs) > 0 {
					req.Payload.ObjectDiffs = diffs
					if asset.EnvTier == "prod" {
						for _, d := range diffs {
							if d.HasBreakingChange {
								riskLevel = "high"
								break
							}
						}
					}
				}
				rbPlan, err := s.worker.RollbackPlan(ctx, worker.RollbackPlanParams{
					Driver: asset.DriverKey,
					Schema: firstNonEmpty(req.Payload.Schema, req.Payload.Database),
					SQL:    req.Payload.SQL,
				})
				if err == nil && rbPlan.Supported {
					rollbackSQL = rbPlan.RollbackSQL
				}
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

func isChangeTicketKind(kind string) bool {
	return kind == "ddl_change" || kind == "dml_change" || kind == "sql_change"
}

func (s *Service) resolvePublishedWorkflow(ctx context.Context, tplID, projectID, envTier, ticketKind, userID string) (db.WorkflowVersion, error) {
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
	var bestTpl *db.WorkflowTemplate
	bestScore := -1
	for i := range tpls {
		t := tpls[i]
		if !t.IsEnabled || t.ActiveVerID == "" || (t.ProjectID != "" && t.ProjectID != projectID) {
			continue
		}
		var match struct {
			EnvTiers    []string `json:"envTiers"`
			TicketKinds []string `json:"ticketKinds"`
		}
		if len(t.MatchJSON) > 0 {
			_ = json.Unmarshal(t.MatchJSON, &match)
		}
		if len(match.EnvTiers) > 0 {
			envMatched := false
			for _, e := range match.EnvTiers {
				if strings.EqualFold(strings.TrimSpace(e), envTier) {
					envMatched = true
					break
				}
			}
			if !envMatched {
				continue
			}
		}
		if len(match.TicketKinds) > 0 && !workflow.MatchTicketKind(match.TicketKinds, ticketKind) {
			continue
		}
		score := 0
		for _, k := range match.TicketKinds {
			lk := strings.ToLower(strings.TrimSpace(k))
			if lk == ticketKind {
				score += 4
				break
			}
			if lk == "sql_change" && isChangeTicketKind(ticketKind) {
				score += 2
			}
		}
		if len(match.EnvTiers) > 0 {
			score += 2
		}
		if t.ProjectID == projectID && projectID != "" {
			score++
		}
		if score > bestScore {
			bestScore = score
			cand := t
			bestTpl = &cand
		}
	}
	if bestTpl != nil {
		return s.store.GetWorkflowVersion(ctx, bestTpl.ActiveVerID)
	}

	// Auto-create a default enterprise approval workflow if none is published yet.
	defaultGraph := workflow.Graph{
		Nodes: []workflow.Node{
			{ID: "start-1", Type: workflow.NodeStart, Position: json.RawMessage(`{"x":40,"y":80}`), Data: workflow.NodeData{Kind: workflow.NodeStart, Label: "工单发起"}},
			{ID: "appr-1", Type: workflow.NodeApproval, Position: json.RawMessage(`{"x":280,"y":80}`), Data: workflow.NodeData{Kind: workflow.NodeApproval, Label: "DBA 审批", Mode: workflow.ApprovalSingle, AssigneeRoles: []string{"dba", "reviewer"}}},
			{ID: "exec-1", Type: workflow.NodeExecute, Position: json.RawMessage(`{"x":520,"y":80}`), Data: workflow.NodeData{Kind: workflow.NodeExecute, Label: "执行节点", ExecMode: "manual"}},
			{ID: "end-1", Type: workflow.NodeEnd, Position: json.RawMessage(`{"x":760,"y":80}`), Data: workflow.NodeData{Kind: workflow.NodeEnd, Label: "结束"}},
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
	if isChangeTicketKind(tkt.TicketKind) && (tkt.TicketState == "pending" || tkt.TicketState == "approved") && !isNonSQLDriver(asset.DriverKey) {
		diffs, diffErr := s.AnalyzeObjectDiffs(ctx, actorUserID, asset, payload.Database, payload.Schema, payload.SQL, payload.ObjectDiffs)
		if diffErr != nil {
			return db.Ticket{}, nil, diffErr
		}
		if len(diffs) > 0 {
			payload.ObjectDiffs = diffs
		}
	}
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

// IsSelfApprovalForbidden reports whether the environment policy enforces Separation of Duties (forbidSelfApproval).
func (s *Service) IsSelfApprovalForbidden(ctx context.Context, envTier string) bool {
	if s.store == nil || strings.TrimSpace(envTier) == "" {
		return false
	}
	envPol, err := s.store.GetEnvPolicy(ctx, envTier)
	if err != nil || len(envPol.PolicyJSON) == 0 {
		return false
	}
	var parsed struct {
		ForbidSelfApproval bool `json:"forbidSelfApproval"`
	}
	if err := json.Unmarshal(envPol.PolicyJSON, &parsed); err != nil {
		return false
	}
	return parsed.ForbidSelfApproval
}

// Cancel withdraws a pending or approved ticket back to 'cancelled' state.
func (s *Service) Cancel(ctx context.Context, ticketID string, actor db.User, isSuperAdmin bool, remark string, clientIP string) (db.Ticket, error) {
	tkt, err := s.store.GetTicketByID(ctx, ticketID)
	if err != nil {
		return db.Ticket{}, err
	}
	if tkt.ApplicantID != actor.ID && !isSuperAdmin {
		return db.Ticket{}, errors.New("仅工单发起人或超级管理员可以撤回工单")
	}
	if tkt.TicketState != "pending" && tkt.TicketState != "approved" {
		return db.Ticket{}, fmt.Errorf("仅审批中或待执行的工单可撤回（当前状态 %s）", tkt.TicketState)
	}
	reasonText := firstNonEmpty(strings.TrimSpace(remark), "发起人撤回工单")
	_, _ = s.store.AddTicketApproval(ctx, db.TicketApproval{
		TicketID:   tkt.ID,
		NodeID:     tkt.CurNodeID,
		ApproverID: actor.ID,
		Decision:   "cancel",
		Remark:     reasonText,
	})
	if err := s.store.UpdateTicketState(ctx, tkt.ID, tkt.CurNodeID, "cancelled", tkt.ExecLogJSON); err != nil {
		return db.Ticket{}, err
	}
	_ = s.audit.Record(ctx, actor.ID, actor.Username, tkt.AssetID, tkt.EnvTier, "ticket", "cancel", tkt.RiskLevel, clientIP, map[string]any{
		"ticketId": tkt.ID,
		"ticketNo": tkt.TicketNo,
		"remark":   reasonText,
	})
	return s.store.GetTicketByID(ctx, tkt.ID)
}

// Comment records a discussion comment on a ticket without advancing workflow state.
func (s *Service) Comment(ctx context.Context, ticketID string, actor db.User, remark string, clientIP string) (db.Ticket, error) {
	text := strings.TrimSpace(remark)
	if text == "" {
		return db.Ticket{}, errors.New("评论内容不能为空")
	}
	tkt, err := s.store.GetTicketByID(ctx, ticketID)
	if err != nil {
		return db.Ticket{}, err
	}
	if _, err := s.store.AddTicketApproval(ctx, db.TicketApproval{
		TicketID:   tkt.ID,
		NodeID:     tkt.CurNodeID,
		ApproverID: actor.ID,
		Decision:   "comment",
		Remark:     text,
	}); err != nil {
		return db.Ticket{}, err
	}
	_ = s.audit.Record(ctx, actor.ID, actor.Username, tkt.AssetID, tkt.EnvTier, "ticket", "approve_comment", tkt.RiskLevel, clientIP, map[string]any{
		"ticketId": tkt.ID,
		"ticketNo": tkt.TicketNo,
		"nodeId":   tkt.CurNodeID,
		"remark":   text,
	})
	return s.store.GetTicketByID(ctx, tkt.ID)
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
	if decision == "approve" && tkt.ApplicantID == actor.ID && s.IsSelfApprovalForbidden(ctx, tkt.EnvTier) {
		return db.Ticket{}, errors.New("当前环境已开启职责分离（禁止自审），发起人不可审批自己提交的工单，请由其他审批人处理或转交审批")
	}

	var payload Payload
	_ = json.Unmarshal(tkt.PayloadJSON, &payload)

	recordedRemark := strings.TrimSpace(req.Remark)
	if decision == "transfer" {
		targetID := strings.TrimSpace(req.TargetID)
		if targetID == "" {
			return db.Ticket{}, errors.New("请选择转交的目标审批人")
		}
		if targetID == actor.ID {
			return db.Ticket{}, errors.New("不能将工单转交给自己")
		}
		targetUser, uErr := s.store.GetUserByID(ctx, targetID)
		if uErr != nil {
			return db.Ticket{}, errors.New("转交目标审批人不存在")
		}
		if !targetUser.IsActive {
			return db.Ticket{}, errors.New("转交目标用户已停用")
		}
		if targetUser.ID == tkt.ApplicantID && s.IsSelfApprovalForbidden(ctx, tkt.EnvTier) {
			return db.Ticket{}, errors.New("当前环境已开启职责分离（禁止自审），不能转交给工单发起人")
		}
		if payload.TransferredApprovers == nil {
			payload.TransferredApprovers = map[string]string{}
		}
		payload.TransferredApprovers[tkt.CurNodeID] = targetUser.ID
		payloadRaw, mErr := json.Marshal(payload)
		if mErr != nil {
			return db.Ticket{}, mErr
		}
		if err := s.store.UpdateTicketPayload(ctx, tkt.ID, payloadRaw); err != nil {
			return db.Ticket{}, err
		}
		targetLabel := firstNonEmpty(targetUser.DisplayName, targetUser.Username)
		if recordedRemark != "" {
			recordedRemark = fmt.Sprintf("转交至 %s：%s", targetLabel, recordedRemark)
		} else {
			recordedRemark = fmt.Sprintf("已转交至 %s 审批", targetLabel)
		}
	}

	if _, err := s.store.AddTicketApproval(ctx, db.TicketApproval{
		TicketID:   tkt.ID,
		NodeID:     tkt.CurNodeID,
		ApproverID: actor.ID,
		Decision:   decision,
		Remark:     recordedRemark,
	}); err != nil {
		return db.Ticket{}, err
	}

	_ = s.audit.Record(ctx, actor.ID, actor.Username, tkt.AssetID, tkt.EnvTier, "ticket", "approve_"+decision, tkt.RiskLevel, clientIP, map[string]any{
		"ticketId":     tkt.ID,
		"nodeId":       tkt.CurNodeID,
		"targetUserId": strings.TrimSpace(req.TargetID),
		"remark":       recordedRemark,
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

	mode := node.Data.EffectiveMode()
	if mode == workflow.ApprovalAll {
		requiredApprovers, err := s.resolveEffectiveNodeApprovers(ctx, tkt, node)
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

	nextStep := workflow.AdvanceAfterNode(graph, tkt.CurNodeID, workflow.EvalContext{
		EnvTier:        tkt.EnvTier,
		TicketKind:     tkt.TicketKind,
		RiskLevel:      tkt.RiskLevel,
		HasDDL:         tkt.TicketKind == "ddl_change" || containsDDL(payload.SQL),
		StatementCount: len(splitSQLStatements(payload.SQL)),
	})
	if err := s.store.UpdateTicketState(ctx, tkt.ID, nextStep.CurrentNodeID, nextStep.WaitingState, tkt.ExecLogJSON); err != nil {
		return db.Ticket{}, err
	}
	return s.store.GetTicketByID(ctx, tkt.ID)
}

func (s *Service) resolveEffectiveNodeApprovers(ctx context.Context, tkt db.Ticket, node workflow.Node) ([]string, error) {
	var base []string
	var err error
	if len(tkt.PayloadJSON) > 0 {
		var payload Payload
		if json.Unmarshal(tkt.PayloadJSON, &payload) == nil && len(payload.TransferredApprovers) > 0 {
			if targetID := strings.TrimSpace(payload.TransferredApprovers[node.ID]); targetID != "" {
				base = []string{targetID}
			}
		}
	}
	if len(base) == 0 {
		base, err = s.resolveNodeApprovers(ctx, node, tkt.ProjectID)
		if err != nil {
			return nil, err
		}
	}
	if s.delegationResolver != nil && len(base) > 0 {
		extra := s.delegationResolver(ctx, base)
		if len(extra) > 0 {
			seen := map[string]bool{}
			merged := make([]string, 0, len(base)+len(extra))
			for _, id := range base {
				if id != "" && !seen[id] {
					seen[id] = true
					merged = append(merged, id)
				}
			}
			for _, id := range extra {
				if id != "" && !seen[id] {
					seen[id] = true
					merged = append(merged, id)
				}
			}
			return merged, nil
		}
	}
	return base, nil
}

// ResolveCurrentApprovers exposes current node approver user IDs for notification routing.
func (s *Service) ResolveCurrentApprovers(ctx context.Context, tkt db.Ticket) ([]string, error) {
	if tkt.CurNodeID == "" || tkt.WorkflowVerID == "" {
		return nil, nil
	}
	ver, err := s.store.GetWorkflowVersion(ctx, tkt.WorkflowVerID)
	if err != nil {
		return nil, err
	}
	graph, err := workflow.ParseGraph(ver.GraphJSON)
	if err != nil {
		return nil, err
	}
	node, ok := workflow.FindNode(graph, tkt.CurNodeID)
	if !ok || node.EffectiveKind() != workflow.NodeApproval {
		return nil, nil
	}
	return s.resolveEffectiveNodeApprovers(ctx, tkt, node)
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
	for _, roleCode := range node.Data.EffectiveAssigneeRoles() {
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
		if !ok || node.EffectiveKind() != workflow.NodeApproval {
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
		if tkt.ApplicantID == userID && s.IsSelfApprovalForbidden(ctx, tkt.EnvTier) {
			continue
		}
		if isSuperAdmin {
			out = append(out, tkt)
			continue
		}
		approvers, err := s.resolveEffectiveNodeApprovers(ctx, tkt, node)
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
	return s.ExecuteWithOptions(ctx, ticketID, executor, clientIP, ExecuteOptions{})
}

// ExecuteWithOptions runs an approved ticket with optional pre-execute drift bypass.
func (s *Service) ExecuteWithOptions(ctx context.Context, ticketID string, executor db.User, clientIP string, opts ExecuteOptions) (db.Ticket, error) {
	tkt, err := s.store.GetTicketByID(ctx, ticketID)
	if err != nil {
		return db.Ticket{}, err
	}
	if tkt.TicketState != "approved" {
		return db.Ticket{}, fmt.Errorf("仅已审批通过的工单可执行（当前状态 %s）", tkt.TicketState)
	}

	var payload Payload
	_ = json.Unmarshal(tkt.PayloadJSON, &payload)

	if !opts.ForceOnDrift && isChangeTicketKind(tkt.TicketKind) && len(payload.ObjectDiffs) > 0 {
		if asset, aErr := s.store.GetAssetByID(ctx, tkt.AssetID); aErr == nil && !isNonSQLDriver(asset.DriverKey) {
			driftRep, dErr := s.CheckPreExecuteDrift(ctx, ticketID, executor.ID)
			if dErr != nil {
				return db.Ticket{}, dErr
			}
			if driftRep.HasDrift {
				return db.Ticket{}, &DriftBlockedError{Report: driftRep}
			}
		}
	}

	if err := s.store.UpdateTicketState(ctx, tkt.ID, tkt.CurNodeID, "executing", tkt.ExecLogJSON); err != nil {
		return db.Ticket{}, err
	}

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
			ReadOnly:     worker.EffectiveReadOnly(asset.DriverKey, tkt.TicketKind == "data_export"),
			Options:      drivers.ApplyInstalledJarOption(s.driversDir, asset.DriverKey, sec.Options),
		}

		nonSQL := isNonSQLDriver(asset.DriverKey)
		searchPathPrefix := ""
		if !nonSQL && !prof.ReadOnly && strings.TrimSpace(payload.Schema) != "" && isPostgresFamily(asset.DriverKey) {
			searchPathPrefix = "SET search_path TO " + quotePgIdent(payload.Schema) + ", public;\n"
		}

		var stmts []string
		if nonSQL {
			stmts = []string{strings.TrimSpace(payload.SQL)}
		} else {
			stmts = splitSQLStatements(payload.SQL)
			if len(stmts) == 0 {
				stmts = []string{payload.SQL}
			}
		}
		if !nonSQL && tkt.TicketKind != "data_export" && !prof.ReadOnly {
			s.capturePreChangeSnapshots(ctx, tkt, asset, prof, payload, stmts, searchPathPrefix, executor.ID)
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
			if handled, entry := executeInfraTicketActionIfNeeded(ctx, asset, sec, stmt, idx, preview); handled {
				if entry.Status == "failed" {
					failed = true
				}
				logs = append(logs, entry)
				s.Broker.Publish(tkt.ID, "statement_done", entry)
				if failed {
					break
				}
				continue
			}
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
				Schema:       strings.TrimSpace(payload.Schema),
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
		if finalState == "succeeded" && isChangeTicketKind(tkt.TicketKind) {
			_, _ = s.RunPostCheck(ctx, tkt.ID, executor.ID)
		}
	}

	_ = s.audit.Record(ctx, executor.ID, executor.Username, tkt.AssetID, tkt.EnvTier, "ticket", "execute", tkt.RiskLevel, clientIP, map[string]any{
		"ticketId":     tkt.ID,
		"ticketNo":     tkt.TicketNo,
		"forceOnDrift": opts.ForceOnDrift,
	})
	return s.store.GetTicketByID(ctx, tkt.ID)
}

// CreateRollbackTicket creates a linked change ticket using precomputed rollback_sql, BeforeDDL exact snapshots, or DML snapshots.
func (s *Service) CreateRollbackTicket(ctx context.Context, ticketID string, applicant db.User, clientIP string) (db.Ticket, error) {
	return s.CreateRollbackTicketWithMode(ctx, ticketID, applicant, clientIP, "auto")
}

// CreateRollbackTicketWithMode creates a rollback ticket selecting exact_object, dml_snapshot, or auto resolution.
func (s *Service) CreateRollbackTicketWithMode(ctx context.Context, ticketID string, applicant db.User, clientIP, mode string) (db.Ticket, error) {
	orig, err := s.store.GetTicketByID(ctx, ticketID)
	if err != nil {
		return db.Ticket{}, err
	}
	var origPayload Payload
	_ = json.Unmarshal(orig.PayloadJSON, &origPayload)

	asset, err := s.store.GetAssetByID(ctx, orig.AssetID)
	if err != nil {
		return db.Ticket{}, err
	}

	rbSQL := ""
	rbSource := "系统自动逆向 SQL"
	mode = strings.ToLower(strings.TrimSpace(mode))

	if mode == "exact_object" {
		rbSQL, rbSource = BuildExactObjectRollbackSQL(origPayload, asset.DriverKey)
	} else if mode == "dml_snapshot" {
		if snaps, sErr := s.store.ListTicketDMLSnapshots(ctx, orig.ID); sErr == nil && len(snaps) > 0 {
			var parts []string
			for _, sn := range snaps {
				if strings.TrimSpace(sn.RollbackSQL) != "" {
					parts = append(parts, strings.TrimSpace(sn.RollbackSQL))
				}
			}
			rbSQL = strings.Join(parts, "\n")
			rbSource = "执行前 DML 快照还原"
		}
	}

	if strings.TrimSpace(rbSQL) == "" {
		rbSQL = strings.TrimSpace(orig.RollbackSQL)
	}
	if strings.TrimSpace(rbSQL) == "" {
		if exactSQL, exactSrc := BuildExactObjectRollbackSQL(origPayload, asset.DriverKey); exactSQL != "" {
			rbSQL = exactSQL
			rbSource = exactSrc
		}
	}
	if strings.TrimSpace(rbSQL) == "" {
		if snaps, sErr := s.store.ListTicketDMLSnapshots(ctx, orig.ID); sErr == nil && len(snaps) > 0 {
			var parts []string
			for _, sn := range snaps {
				if strings.TrimSpace(sn.RollbackSQL) != "" {
					parts = append(parts, strings.TrimSpace(sn.RollbackSQL))
				}
			}
			rbSQL = strings.Join(parts, "\n")
			rbSource = "执行前 DML 快照还原"
		}
	}
	if strings.TrimSpace(rbSQL) == "" {
		return db.Ticket{}, errors.New("原工单未包含可用的回滚 SQL、BeforeDDL 原定义或 DML 快照")
	}

	rbKind := "sql_change"
	if orig.TicketKind == "ddl_change" || orig.TicketKind == "dml_change" {
		if containsDDL(rbSQL) {
			rbKind = "ddl_change"
		} else {
			rbKind = "dml_change"
		}
	}

	return s.Submit(ctx, applicant, SubmitRequest{
		TicketKind: rbKind,
		ProjectID:  orig.ProjectID,
		AssetID:    orig.AssetID,
		Title:      "回滚工单: " + orig.TicketNo + " - " + orig.Title,
		Payload: Payload{
			SQL:            rbSQL,
			Database:       origPayload.Database,
			Schema:         origPayload.Schema,
			Reason:         fmt.Sprintf("回滚来源：%s（关联原工单 %s）", rbSource, orig.TicketNo),
			ParentTicketID: orig.ID,
			ParentTicketNo: orig.TicketNo,
		},
	}, clientIP)
}

func isNonSQLDriver(driverKey string) bool {
	d := strings.ToLower(strings.TrimSpace(driverKey))
	if d == "" {
		return false
	}
	for _, kw := range []string{
		"mongo", "documentdb",
		"redis", "valkey", "keydb", "dragonfly",
		"elastic", "opensearch",
		"kafka", "rabbitmq", "rocketmq", "pulsar", "nats", "activemq", "servicebus", "mqtt",
		"nacos", "consul", "etcd", "zookeeper",
		"neo4j", "nebula",
		"influx", "prometheus",
	} {
		if strings.Contains(d, kw) {
			return true
		}
	}
	return d == "zk"
}

func executeTicketHTTP(ctx context.Context, targetURL, user, password, method, contentType string, extraHeaders map[string]string, body []byte) (int, []byte, error) {
	var bodyReader io.Reader
	if len(body) > 0 {
		bodyReader = bytes.NewReader(body)
	}
	req, err := http.NewRequestWithContext(ctx, method, targetURL, bodyReader)
	if err != nil {
		return 0, nil, err
	}
	if len(body) > 0 {
		if contentType == "" {
			contentType = "application/json"
		}
		req.Header.Set("Content-Type", contentType)
	}
	for k, v := range extraHeaders {
		if k != "" && v != "" {
			req.Header.Set(k, v)
		}
	}
	if (user != "" || password != "") && req.Header.Get("Authorization") == "" {
		req.SetBasicAuth(user, password)
	}
	client := &http.Client{
		Timeout: 8 * time.Second,
		Transport: &http.Transport{
			TLSClientConfig: &tls.Config{InsecureSkipVerify: true},
		},
	}
	resp, err := client.Do(req)
	if err != nil {
		return 0, nil, err
	}
	defer resp.Body.Close()
	raw, err := io.ReadAll(io.LimitReader(resp.Body, 512*1024))
	return resp.StatusCode, raw, err
}

func executeInfraTicketActionIfNeeded(ctx context.Context, asset db.Asset, sec crypto.SecretBlob, rawStmt string, idx int, preview string) (bool, ExecStatementLog) {
	trimmed := strings.TrimSpace(rawStmt)
	if !strings.HasPrefix(trimmed, "{") {
		return false, ExecStatementLog{}
	}
	var cmd struct {
		Action     string `json:"__quesailAction"`
		Index      string `json:"index"`
		DocID      string `json:"docId"`
		Method     string `json:"method"`
		Path       string `json:"path"`
		Body       any    `json:"body"`
		Namespace  string `json:"namespace"`
		DataID     string `json:"dataId"`
		Group      string `json:"group"`
		Content    string `json:"content"`
		ConfigType string `json:"configType"`
		Key        string `json:"key"`
		Value      string `json:"value"`
	}
	if err := json.Unmarshal([]byte(trimmed), &cmd); err != nil || strings.TrimSpace(cmd.Action) == "" {
		return false, ExecStatementLog{}
	}

	scheme := "http"
	if tlsOpt := strings.TrimSpace(sec.Options["tls"]); strings.EqualFold(tlsOpt, "true") || tlsOpt == "1" {
		scheme = "https"
	}
	baseURL := fmt.Sprintf("%s://%s:%d", scheme, asset.Host, asset.Port)
	start := time.Now()
	entry := ExecStatementLog{
		Index:      idx,
		SQLPreview: preview,
		Status:     "succeeded",
	}

	encodeBody := func(v any) []byte {
		if v == nil {
			return nil
		}
		if s, ok := v.(string); ok {
			return []byte(s)
		}
		b, _ := json.Marshal(v)
		return b
	}

	var (
		code   int
		err    error
		resRaw []byte
	)
	switch cmd.Action {
	case "es_rest":
		p := strings.TrimSpace(cmd.Path)
		if !strings.HasPrefix(p, "/") || strings.Contains(p, "://") || strings.ContainsAny(p, "\r\n") || strings.Contains(p, "..") {
			err = errors.New("检测到非法 ES REST 路径")
		} else {
			method := strings.ToUpper(firstNonEmpty(strings.TrimSpace(cmd.Method), http.MethodGet))
			code, resRaw, err = executeTicketHTTP(ctx, baseURL+p, asset.Username, sec.Password, method, "application/json", nil, encodeBody(cmd.Body))
		}
	case "es_doc_upsert":
		if strings.TrimSpace(cmd.Index) == "" {
			err = errors.New("ES 索引名不能为空")
		} else {
			method := http.MethodPost
			target := baseURL + "/" + url.PathEscape(cmd.Index) + "/_doc"
			if strings.TrimSpace(cmd.DocID) != "" {
				method = http.MethodPut
				target += "/" + url.PathEscape(cmd.DocID)
			}
			code, resRaw, err = executeTicketHTTP(ctx, target, asset.Username, sec.Password, method, "application/json", nil, encodeBody(cmd.Body))
		}
	case "es_doc_delete":
		if strings.TrimSpace(cmd.Index) == "" || strings.TrimSpace(cmd.DocID) == "" {
			err = errors.New("ES 索引名与文档 ID 不能为空")
		} else {
			target := baseURL + "/" + url.PathEscape(cmd.Index) + "/_doc/" + url.PathEscape(cmd.DocID)
			code, resRaw, err = executeTicketHTTP(ctx, target, asset.Username, sec.Password, http.MethodDelete, "application/json", nil, nil)
		}
	case "es_index_create":
		if strings.TrimSpace(cmd.Index) == "" {
			err = errors.New("ES 索引名不能为空")
		} else {
			code, resRaw, err = executeTicketHTTP(ctx, baseURL+"/"+url.PathEscape(cmd.Index), asset.Username, sec.Password, http.MethodPut, "application/json", nil, encodeBody(cmd.Body))
		}
	case "es_index_delete":
		if strings.TrimSpace(cmd.Index) == "" {
			err = errors.New("ES 索引名不能为空")
		} else {
			code, resRaw, err = executeTicketHTTP(ctx, baseURL+"/"+url.PathEscape(cmd.Index), asset.Username, sec.Password, http.MethodDelete, "application/json", nil, nil)
		}
	case "nacos_publish":
		if strings.TrimSpace(cmd.DataID) == "" {
			err = errors.New("Nacos dataId 不能为空")
		} else {
			form := url.Values{}
			form.Set("dataId", cmd.DataID)
			form.Set("group", firstNonEmpty(cmd.Group, "DEFAULT_GROUP"))
			form.Set("content", cmd.Content)
			if strings.TrimSpace(cmd.ConfigType) != "" {
				form.Set("type", strings.TrimSpace(cmd.ConfigType))
			}
			if ns := strings.TrimSpace(cmd.Namespace); ns != "" && ns != "public" {
				form.Set("tenant", ns)
			}
			code, resRaw, err = executeTicketHTTP(ctx, baseURL+"/nacos/v1/cs/configs", asset.Username, sec.Password, http.MethodPost, "application/x-www-form-urlencoded", nil, []byte(form.Encode()))
		}
	case "nacos_delete":
		if strings.TrimSpace(cmd.DataID) == "" {
			err = errors.New("Nacos dataId 不能为空")
		} else {
			grp := firstNonEmpty(cmd.Group, "DEFAULT_GROUP")
			u := fmt.Sprintf("%s/nacos/v1/cs/configs?dataId=%s&group=%s", baseURL, url.QueryEscape(cmd.DataID), url.QueryEscape(grp))
			if ns := strings.TrimSpace(cmd.Namespace); ns != "" && ns != "public" {
				u += "&tenant=" + url.QueryEscape(ns)
			}
			code, resRaw, err = executeTicketHTTP(ctx, u, asset.Username, sec.Password, http.MethodDelete, "", nil, nil)
		}
	case "consul_put":
		if strings.TrimSpace(cmd.Key) == "" {
			err = errors.New("Consul key 不能为空")
		} else {
			headers := map[string]string{}
			pass := ""
			if sec.Password != "" {
				headers["X-Consul-Token"] = sec.Password
			}
			if asset.Username != "" {
				pass = sec.Password
			}
			code, resRaw, err = executeTicketHTTP(ctx, baseURL+"/v1/kv/"+strings.TrimLeft(cmd.Key, "/"), asset.Username, pass, http.MethodPut, "text/plain; charset=utf-8", headers, []byte(cmd.Value))
		}
	case "consul_delete":
		if strings.TrimSpace(cmd.Key) == "" {
			err = errors.New("Consul key 不能为空")
		} else {
			headers := map[string]string{}
			pass := ""
			if sec.Password != "" {
				headers["X-Consul-Token"] = sec.Password
			}
			if asset.Username != "" {
				pass = sec.Password
			}
			code, resRaw, err = executeTicketHTTP(ctx, baseURL+"/v1/kv/"+strings.TrimLeft(cmd.Key, "/"), asset.Username, pass, http.MethodDelete, "", headers, nil)
		}
	default:
		return false, ExecStatementLog{}
	}

	entry.ElapsedMs = time.Since(start).Milliseconds()
	if err != nil {
		entry.Status = "failed"
		entry.Error = err.Error()
	} else if code >= 400 {
		entry.Status = "failed"
		msg := strings.TrimSpace(string(resRaw))
		if len(msg) > 240 {
			msg = msg[:240]
		}
		entry.Error = fmt.Sprintf("HTTP %d: %s", code, msg)
	} else {
		entry.AffectedRows = 1
	}
	return true, entry
}

func firstNonEmpty(a, b string) string {
	if a != "" {
		return a
	}
	return b
}

func containsDDL(sqlText string) bool {
	stmts := splitSQLStatements(sqlText)
	if len(stmts) == 0 {
		stmts = []string{sqlText}
	}
	for _, stmt := range stmts {
		clean := strings.TrimSpace(stripLeadingSQLComments(stmt))
		if clean == "" {
			continue
		}
		kw, _ := nextWord(clean, 0)
		switch strings.ToUpper(kw) {
		case "CREATE", "ALTER", "DROP", "TRUNCATE", "RENAME", "COMMENT":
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
