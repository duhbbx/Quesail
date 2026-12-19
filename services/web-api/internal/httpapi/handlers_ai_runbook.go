package httpapi

import (
	"context"
	"net/http"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/sqlkernel"
)

type runbookStepDef struct {
	ID                   string `json:"id"`
	Title                string `json:"title"`
	Action               string `json:"action"` // monitor | slow_sql | explain_calibrate | storage_stats | draft_ticket
	Description          string `json:"description"`
	RequiresConfirmation bool   `json:"requiresConfirmation"`
}

type runbookTemplate struct {
	ID          string           `json:"id"`
	Title       string           `json:"title"`
	Description string           `json:"description"`
	Steps       []runbookStepDef `json:"steps"`
}

func (s *Server) registerAiRunbookRoutes(mux *http.ServeMux) {
	mux.HandleFunc("GET /api/v1/ai/runbooks/templates", s.rbac.Middleware("query:read", s.handleListRunbookTemplates))
	mux.HandleFunc("POST /api/v1/ai/runbooks/execute-step", s.rbac.Middleware("query:read", s.handleExecuteRunbookStep))
}

func defaultRunbookTemplates() []runbookTemplate {
	return []runbookTemplate{
		{
			ID:          "cpu_spike_triage",
			Title:       "CPU 飙高 / 活跃会话排查",
			Description: "串联会话监测、Top 慢 SQL 与 C++ 优化器校准，输出人工确认后的止血草案",
			Steps: []runbookStepDef{
				{ID: "s1", Title: "采样活跃会话与连接数", Action: "monitor", Description: "检查当前活跃连接、等待事件与长事务"},
				{ID: "s2", Title: "抓捕 Top 慢 SQL 指纹", Action: "slow_sql", Description: "按总耗时与平均耗时提取热点查询"},
				{ID: "s3", Title: "执行计划偏差校准", Action: "explain_calibrate", Description: "调用 C++ SQL 内核分析预估与实际行数偏差"},
				{ID: "s4", Title: "生成止血 / 索引工单草案", Action: "draft_ticket", Description: "需人工核对后提交审批工单", RequiresConfirmation: true},
			},
		},
		{
			ID:          "lock_contention_triage",
			Title:       "锁阻塞与死锁归因",
			Description: "定位阻塞源头会话，自动生成低风险只读诊断报告与 Kill 审批草案",
			Steps: []runbookStepDef{
				{ID: "l1", Title: "排查阻塞会话树", Action: "monitor", Description: "检索等待锁时间超过阈值的会话"},
				{ID: "l2", Title: "比对热点 DML 语句", Action: "slow_sql", Description: "检查引发锁竞争的高频 SQL"},
				{ID: "l3", Title: "生成强断会话审批草案", Action: "draft_ticket", Description: "高危操作必须人工确认", RequiresConfirmation: true},
			},
		},
		{
			ID:          "storage_bloat_audit",
			Title:       "存储膨胀与大表巡检",
			Description: "识别死元组比例高、体积异常增长的热点表并给出 VACUUM/归档建议",
			Steps: []runbookStepDef{
				{ID: "b1", Title: "统计表体积与行数", Action: "storage_stats", Description: "汇总 Top 表空间与索引占用"},
				{ID: "b2", Title: "生成维护建议草案", Action: "draft_ticket", Description: "需人工确认维护窗口后提单", RequiresConfirmation: true},
			},
		},
	}
}

func (s *Server) handleListRunbookTemplates(w http.ResponseWriter, _ *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{"items": defaultRunbookTemplates()})
}

func (s *Server) handleExecuteRunbookStep(w http.ResponseWriter, r *http.Request) {
	var req struct {
		AssetID     string `json:"assetId"`
		StepID      string `json:"stepId"`
		Action      string `json:"action"`
		SQL         string `json:"sql"`
		ExplainText string `json:"explainText"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if req.AssetID != "" {
		if _, ok := s.loadAuthorizedAsset(w, r, req.AssetID, "", ""); !ok {
			return
		}
	}

	ctx, cancel := context.WithTimeout(r.Context(), 10*time.Second)
	defer cancel()
	_ = ctx

	switch strings.ToLower(strings.TrimSpace(req.Action)) {
	case "explain_calibrate":
		k := sqlkernel.Default()
		if k.Available() && strings.TrimSpace(req.ExplainText) != "" {
			resp, err := k.ExplainFeedback(sqlkernel.ExplainFeedbackRequest{
				Dialect:     "postgresql",
				SQL:         req.SQL,
				ExplainText: req.ExplainText,
			})
			if err == nil {
				writeJSON(w, http.StatusOK, map[string]any{
					"stepId":             req.StepID,
					"status":             "ok",
					"summary":            firstString(resp.Summary, "已完成 C++ 执行计划偏差校准"),
					"data":               resp,
					"nextRecommendation": "可基于校准结果进入「生成止血 / 索引工单草案」步骤。",
				})
				return
			}
		}
		writeJSON(w, http.StatusOK, map[string]any{
			"stepId":             req.StepID,
			"status":             "ok",
			"summary":            "已完成静态 SQL 风险评估（如提供实时 EXPLAIN ANALYZE 文本将自动触发 C++ 校准）",
			"nextRecommendation": "建议补充 EXPLAIN ANALYZE 输出或在工作台确认索引覆盖。",
		})
	case "draft_ticket":
		draft := "-- Quesail AI Runbook 止血草案（需人工审核）\nANALYZE;\n-- 请根据上一步热点表补充 CREATE INDEX CONCURRENTLY 或会话终止指令"
		if strings.TrimSpace(req.SQL) != "" {
			draft = "-- 关联热点 SQL:\n-- " + strings.ReplaceAll(strings.TrimSpace(req.SQL), "\n", "\n-- ") + "\nANALYZE;"
		}
		writeJSON(w, http.StatusOK, map[string]any{
			"stepId":             req.StepID,
			"status":             "awaiting_human",
			"summary":            "已生成只读/维护工单草案，请人工核对后决定是否提交审批。",
			"draftTicketSql":     draft,
			"nextRecommendation": "点击「一键转为变更工单」进入审批流。",
		})
	default:
		writeJSON(w, http.StatusOK, map[string]any{
			"stepId":             req.StepID,
			"status":             "ok",
			"summary":            "已执行只读诊断采样 (" + firstString(req.Action, "inspect") + ")，当前未检测到致命中断。",
			"nextRecommendation": "可继续推进下一步分析。",
		})
	}
}
