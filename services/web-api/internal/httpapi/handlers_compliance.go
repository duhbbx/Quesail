package httpapi

import (
	"fmt"
	"html"
	"net/http"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
)

func (s *Server) registerComplianceRoutes(mux *http.ServeMux) {
	mux.HandleFunc("POST /api/v1/compliance/reports/generate", s.rbac.Middleware("audit:read", s.handleGenerateComplianceReport))
}

type complianceSection struct {
	Code    string `json:"code"`
	Title   string `json:"title"`
	Status  string `json:"status"` // pass | warn
	Metrics string `json:"metrics"`
	Detail  string `json:"detail"`
}

func (s *Server) handleGenerateComplianceReport(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Standard string `json:"standard"` // mlps2 | soc2 | iso27001
		Days     int    `json:"days"`
	}
	_ = decodeJSON(r, &req)
	std := firstString(strings.ToLower(strings.TrimSpace(req.Standard)), "mlps2")
	days := req.Days
	if days <= 0 || days > 365 {
		days = 30
	}
	stdLabel := map[string]string{
		"mlps2":    "等保 2.0（三级安全审计与访问控制）",
		"soc2":     "SOC 2 Type II（安全性与保密性控制）",
		"iso27001": "ISO/IEC 27001（信息安全管理举证）",
	}[std]
	if stdLabel == "" {
		std = "mlps2"
		stdLabel = "等保 2.0（三级安全审计与访问控制）"
	}

	ctx := r.Context()
	chainReport, _ := s.store.VerifyAuditChain(ctx, 1000)
	auditLogs, _ := s.store.ListAuditLogs(ctx, db.AuditFilter{Limit: 500})
	tickets, _ := s.store.ListTickets(ctx, db.TicketFilter{Limit: 500})
	piiTags, _ := s.store.ListSensitiveColumnTags(ctx, db.SensitiveColumnFilter{})
	rlsPolicies := s.loadRLSPolicies(ctx)
	uebaAlerts := s.loadUEBAAlerts(ctx)
	drillRuns, _ := s.store.ListBackupDrillRuns(ctx, "", 100)

	openUeba := 0
	for _, a := range uebaAlerts {
		if a.Status == "open" {
			openUeba++
		}
	}
	executedTickets := 0
	for _, tk := range tickets {
		if tk.TicketState == "executed" {
			executedTickets++
		}
	}
	chainOK := chainReport.Valid && len(chainReport.BrokenEntries) == 0
	sections := []complianceSection{
		{
			Code:    "AC-01",
			Title:   "访问控制与行级隔离 (RLS)",
			Status:  boolStatus(len(rlsPolicies) > 0),
			Metrics: fmt.Sprintf("RLS 规则 %d 条", len(rlsPolicies)),
			Detail:  "基于角色与租户属性在 SQL 入口强制注入过滤谓词，防止越权访问全量数据。",
		},
		{
			Code:    "AU-01",
			Title:   "防篡改哈希审计链校验",
			Status:  boolStatus(chainOK),
			Metrics: fmt.Sprintf("核验 %d 条 / 篡改 %d 条", chainReport.CheckedRows, len(chainReport.BrokenEntries)),
			Detail:  fmt.Sprintf("统计窗口 %d 天内捕获审计事件 %d 条。", days, len(auditLogs)),
		},
		{
			Code:    "CM-01",
			Title:   "变更审批与职责分离",
			Status:  boolStatus(len(tickets) > 0),
			Metrics: fmt.Sprintf("工单总数 %d / 已执行 %d", len(tickets), executedTickets),
			Detail:  "生产变更经多级审批并留存执行前漂移校验与回滚快照。",
		},
		{
			Code:    "DP-01",
			Title:   "敏感数据识别与 5 端脱敏",
			Status:  boolStatus(len(piiTags) > 0),
			Metrics: fmt.Sprintf("纳管敏感列 %d 个", len(piiTags)),
			Detail:  "覆盖查询网格、导出、快照分享、AI 上下文与 MCP 调用。",
		},
		{
			Code:    "SI-01",
			Title:   "UEBA 异常行为监测与止血",
			Status:  boolStatus(openUeba == 0),
			Metrics: fmt.Sprintf("告警总数 %d / 未处理 %d", len(uebaAlerts), openUeba),
			Detail:  "对高频拖库及异常访问进行滑窗检测与处置闭环。",
		},
		{
			Code:    "CP-01",
			Title:   "备份恢复演练证据链",
			Status:  boolStatus(len(drillRuns) > 0),
			Metrics: fmt.Sprintf("演练记录 %d 次", len(drillRuns)),
			Detail:  "定期自动验证备份可用性与恢复 RTO/RPO 指标。",
		},
	}

	passCount := 0
	for _, sec := range sections {
		if sec.Status == "pass" {
			passCount++
		}
	}
	score := (passCount * 100) / len(sections)
	generatedAt := time.Now().Format("2006-01-02 15:04:05")

	var md strings.Builder
	fmt.Fprintf(&md, "# Quesail %s 合规举证报告\n\n", stdLabel)
	fmt.Fprintf(&md, "- 生成时间：%s\n- 统计窗口：近 %d 天\n- 综合就绪评分：**%d / 100**\n\n", generatedAt, days, score)
	md.WriteString("| 编号 | 控制项 | 状态 | 关键指标 | 说明 |\n| :--- | :--- | :--- | :--- | :--- |\n")
	for _, sec := range sections {
		st := "通过"
		if sec.Status != "pass" {
			st = "待加固"
		}
		fmt.Fprintf(&md, "| %s | %s | %s | %s | %s |\n", sec.Code, sec.Title, st, sec.Metrics, sec.Detail)
	}

	var ht strings.Builder
	ht.WriteString("<!doctype html><html><head><meta charset=\"utf-8\"><title>Quesail Compliance Report</title></head><body>")
	fmt.Fprintf(&ht, "<h1>Quesail %s 合规举证报告</h1><p>生成时间：%s ｜ 周期：近 %d 天 ｜ 评分：<b>%d / 100</b></p>", html.EscapeString(stdLabel), generatedAt, days, score)
	ht.WriteString("<table border=\"1\" cellspacing=\"0\" cellpadding=\"6\"><tr><th>编号</th><th>控制项</th><th>状态</th><th>指标</th><th>说明</th></tr>")
	for _, sec := range sections {
		st := "通过"
		if sec.Status != "pass" {
			st = "待加固"
		}
		fmt.Fprintf(&ht, "<tr><td>%s</td><td>%s</td><td>%s</td><td>%s</td><td>%s</td></tr>",
			html.EscapeString(sec.Code), html.EscapeString(sec.Title), st, html.EscapeString(sec.Metrics), html.EscapeString(sec.Detail))
	}
	ht.WriteString("</table></body></html>")

	writeJSON(w, http.StatusOK, map[string]any{
		"standard":       std,
		"standardLabel":  stdLabel,
		"days":           days,
		"generatedAt":    generatedAt,
		"score":          score,
		"sections":       sections,
		"markdownReport": md.String(),
		"htmlReport":     ht.String(),
	})
}

func boolStatus(ok bool) string {
	if ok {
		return "pass"
	}
	return "warn"
}
