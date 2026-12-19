package httpapi

import (
	"encoding/json"
	"fmt"
	"net/http"
	"sort"
	"strconv"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

type aiopsRootCause struct {
	Rank       int      `json:"rank"`
	Title      string   `json:"title"`
	Category   string   `json:"category"` // lock_contention | slow_sql | connection_exhaustion | recent_change
	Confidence float64  `json:"confidence"`
	Summary    string   `json:"summary"`
	Evidence   []string `json:"evidence"`
}

type aiopsMitigationDraft struct {
	Kind       string `json:"kind"` // kill_session_ticket | index_tuning | conn_pool_guard
	Title      string `json:"title"`
	ReadOnly   bool   `json:"readOnly"`
	SQL        string `json:"sql"`
	TargetNote string `json:"targetNote"`
}

type monitorLockEdge struct {
	WaiterPID  string `json:"waiterPid"`
	BlockerPID string `json:"blockerPid"`
	LockMode   string `json:"lockMode"`
	Object     string `json:"object"`
}

func (s *Server) registerAIOpsRoutes(mux *http.ServeMux) {
	mux.HandleFunc("POST /api/v1/aiops/{assetId}/attribute", s.rbac.Middleware("query:read", s.handleAIOpsAttribute))
	mux.HandleFunc("GET /api/v1/aiops/incidents", s.rbac.Middleware("query:read", s.handleListAIOpsIncidents))
}

func buildKillSessionSQL(driverKey, sessionID string) string {
	d := strings.ToLower(strings.TrimSpace(driverKey))
	sid := strings.TrimSpace(sessionID)
	switch {
	case strings.Contains(d, "postgres") || strings.Contains(d, "kingbase") || strings.Contains(d, "opengauss"):
		return fmt.Sprintf("SELECT pg_terminate_backend(%s);", sid)
	case strings.Contains(d, "mysql") || strings.Contains(d, "mariadb") || strings.Contains(d, "tidb"):
		return fmt.Sprintf("KILL %s;", sid)
	case strings.Contains(d, "sqlserver") || strings.Contains(d, "mssql"):
		return fmt.Sprintf("KILL %s;", sid)
	case strings.Contains(d, "dm"):
		return fmt.Sprintf("SP_CLOSE_SESSION(%s);", sid)
	default:
		return fmt.Sprintf("-- 需管理员终止高危会话: session_id=%s", sid)
	}
}

func (s *Server) handleAIOpsAttribute(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req struct {
		TriggerKind   string `json:"triggerKind"` // auto | slow_sql | lock_block | connection_spike
		LookbackHours int    `json:"lookbackHours"`
	}
	_ = decodeJSON(r, &req)
	if req.LookbackHours <= 0 || req.LookbackHours > 168 {
		req.LookbackHours = 24
	}
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "profile_error", err.Error())
		return
	}

	spanCtx, endSpan := s.tracer.StartSpan(r.Context(), "worker", "aiops.attribute", map[string]string{"assetId": asset.ID})
	mon, monErr := s.worker.DBMonitor(spanCtx, worker.DBMonitorParams{
		RequestID: db.NewUUIDv7(), TenantUserID: actor.User.ID, Profile: prof,
	})
	slowRes, slowErr := s.worker.SlowSQL(spanCtx, worker.SlowSQLParams{
		RequestID: db.NewUUIDv7(), TenantUserID: actor.User.ID, Profile: prof, Limit: 10,
	})
	endSpan("ok", "")

	var sessions []monitorSessionItem
	var lockEdges []monitorLockEdge
	if monErr == nil {
		_ = json.Unmarshal(mon.Sessions, &sessions)
		_ = json.Unmarshal(mon.LockEdges, &lockEdges)
	}

	// Build Blocking Tree root blockers
	waitersByBlocker := make(map[string][]monitorLockEdge)
	isWaiter := make(map[string]bool)
	for _, e := range lockEdges {
		if e.BlockerPID != "" {
			waitersByBlocker[e.BlockerPID] = append(waitersByBlocker[e.BlockerPID], e)
		}
		if e.WaiterPID != "" {
			isWaiter[e.WaiterPID] = true
		}
	}
	sessionByID := make(map[string]monitorSessionItem, len(sessions))
	for _, sess := range sessions {
		sid := firstString(sess.SessionID, sess.ID)
		if sid != "" {
			sessionByID[sid] = sess
		}
	}

	var rootCauses []aiopsRootCause
	var drafts []aiopsMitigationDraft

	// 1. Analyze Lock Contention / Blocking Tree
	var rootBlockers []string
	for blockerPID := range waitersByBlocker {
		if !isWaiter[blockerPID] {
			rootBlockers = append(rootBlockers, blockerPID)
		}
	}
	sort.Strings(rootBlockers)
	if len(lockEdges) > 0 {
		leadBlocker := lockEdges[0].BlockerPID
		if len(rootBlockers) > 0 && rootBlockers[0] != "" {
			leadBlocker = rootBlockers[0]
		}
		waitCount := len(waitersByBlocker[leadBlocker])
		bs := sessionByID[leadBlocker]
		blockerSQL := firstString(bs.SQLText, firstString(bs.SQL, "(未采集到源 SQL)"))
		rootCauses = append(rootCauses, aiopsRootCause{
			Rank:       len(rootCauses) + 1,
			Title:      fmt.Sprintf("锁阻塞链根因：会话 #%s 阻塞了 %d 个下游事务", leadBlocker, waitCount),
			Category:   "lock_contention",
			Confidence: 0.94,
			Summary:    fmt.Sprintf("阻塞用户 %s (耗时 %d ms) 持锁未释放，触发 %d 条等待边。", firstString(bs.User, "-"), bs.DurationMs, len(lockEdges)),
			Evidence:   []string{"根阻塞会话: " + leadBlocker, "持锁 SQL: " + blockerSQL},
		})
		killSQL := buildKillSessionSQL(asset.DriverKey, leadBlocker)
		drafts = append(drafts, aiopsMitigationDraft{
			Kind:       "kill_session_ticket",
			Title:      fmt.Sprintf("只读止血草案：提交终止根阻塞会话 #%s 审批单", leadBlocker),
			ReadOnly:   true,
			SQL:        killSQL,
			TargetNote: "高危会话终止建议通过变更工单双人复核执行",
		})
	}

	// 2. Analyze Slow SQL & run read-only EXPLAIN on top slow digest if plausible SELECT
	var explainPreview string
	if slowErr == nil && len(slowRes.Entries) > 0 {
		top := slowRes.Entries[0]
		if strings.HasPrefix(strings.ToUpper(strings.TrimSpace(top.SQLDigest)), "SELECT") {
			if expRes, eErr := s.worker.Explain(r.Context(), worker.ExplainParams{
				RequestID: db.NewUUIDv7(), TenantUserID: actor.User.ID, Profile: prof, SQL: top.SQLDigest,
			}); eErr == nil {
				explainPreview = expRes.PlanText
			}
		}
		rootCauses = append(rootCauses, aiopsRootCause{
			Rank:       len(rootCauses) + 1,
			Title:      fmt.Sprintf("高频慢 SQL 热点：最大耗时 %.1f ms (执行 %d 次)", top.MaxTimeMs, top.ExecCount),
			Category:   "slow_sql",
			Confidence: 0.87,
			Summary:    fmt.Sprintf("总累计耗时 %.1f ms，扫描行数 %d。", top.TotalTimeMs, top.RowsExamined),
			Evidence:   []string{"Top SQL 指纹: " + top.SQLDigest},
		})
		drafts = append(drafts, aiopsMitigationDraft{
			Kind:       "index_tuning",
			Title:      "慢查询只读止血与索引优化草案",
			ReadOnly:   true,
			SQL:        "-- 请核查以下慢 SQL 的 WHERE/JOIN 字段并评估联合索引:\n-- " + top.SQLDigest,
			TargetNote: "建议先在开发/预发库通过 EXPLAIN 对比执行计划后再提工单加索引",
		})
	}

	// 3. Correlate recent executed change tickets within lookback window
	cutoffMs := time.Now().Add(-time.Duration(req.LookbackHours) * time.Hour).UnixMilli()
	var matchedTickets []map[string]any
	if tickets, tErr := s.store.ListTickets(r.Context(), db.TicketFilter{Limit: 40}); tErr == nil {
		for _, tkt := range tickets {
			if tkt.AssetID == asset.ID && tkt.CreatedMs >= cutoffMs {
				matchedTickets = append(matchedTickets, map[string]any{
					"ticketNo": tkt.TicketNo,
					"title":    tkt.Title,
					"state":    tkt.TicketState,
					"created":  tkt.CreatedMs,
				})
			}
		}
	}
	if len(matchedTickets) > 0 {
		rootCauses = append(rootCauses, aiopsRootCause{
			Rank:       len(rootCauses) + 1,
			Title:      fmt.Sprintf("近期变更关联：过去 %d 小时存在 %d 笔该资产变更工单", req.LookbackHours, len(matchedTickets)),
			Category:   "recent_change",
			Confidence: 0.72,
			Summary:    "高频性能抖动或锁等待常与最近上线 DDL/批量 DML 存在时间重叠。",
			Evidence:   []string{"最近工单号: " + fmt.Sprintf("%v", matchedTickets[0]["ticketNo"])},
		})
	}

	// 4. Connection pool saturation heuristics
	activeCnt := 0
	for _, sess := range sessions {
		if !strings.EqualFold(sess.State, "idle") {
			activeCnt++
		}
	}
	if len(sessions) >= 40 || activeCnt >= 20 {
		rootCauses = append(rootCauses, aiopsRootCause{
			Rank:       len(rootCauses) + 1,
			Title:      fmt.Sprintf("连接池高压告警：总会话 %d (活跃 %d)", len(sessions), activeCnt),
			Category:   "connection_exhaustion",
			Confidence: 0.85,
			Summary:    "建议在工作台稳定性守卫中降低单租户/单资产最大并发并开启慢查询熔断。",
			Evidence:   []string{"active=" + strconv.Itoa(activeCnt) + ", total=" + strconv.Itoa(len(sessions))},
		})
	}

	if len(rootCauses) == 0 {
		rootCauses = append(rootCauses, aiopsRootCause{
			Rank:       1,
			Title:      "当前未检测到活跃锁阻塞或异常慢查询尖刺",
			Category:   "healthy",
			Confidence: 0.90,
			Summary:    fmt.Sprintf("实时采集会话数 %d，慢 SQL 指纹 %d 条。", len(sessions), len(slowRes.Entries)),
			Evidence:   []string{"系统指标正常"},
		})
	}

	severity := "info"
	if len(lockEdges) > 0 || activeCnt >= 20 {
		severity = "critical"
	} else if len(slowRes.Entries) > 0 {
		severity = "warning"
	}
	summary := rootCauses[0].Title

	rcBytes, _ := json.Marshal(rootCauses)
	drBytes, _ := json.Marshal(drafts)
	evBytes, _ := json.Marshal(map[string]any{
		"sessionCount":   len(sessions),
		"activeSessions": activeCnt,
		"lockEdges":      lockEdges,
		"rootBlockers":   rootBlockers,
		"slowQueries":    slowRes.Entries,
		"explainPreview": explainPreview,
		"recentTickets":  matchedTickets,
	})

	saved, sErr := s.store.SaveAIOpsIncidentReport(r.Context(), db.AIOpsIncidentReport{
		AssetID:        asset.ID,
		AssetName:      asset.AssetName,
		TriggerKind:    firstString(req.TriggerKind, "manual"),
		Severity:       severity,
		Summary:        summary,
		RootCausesJSON: rcBytes,
		DraftsJSON:     drBytes,
		EvidenceJSON:   evBytes,
		CreatedBy:      actor.User.Username,
		CreatedMs:      time.Now().UnixMilli(),
	})
	if sErr != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", sErr.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, asset.ID, asset.EnvTier, "aiops", "attribute_incident", "low", clientIP(r), map[string]any{
		"reportId": saved.ID, "severity": severity, "rootCauses": len(rootCauses),
	})
	writeJSON(w, http.StatusOK, map[string]any{"report": saved})
}

func (s *Server) handleListAIOpsIncidents(w http.ResponseWriter, r *http.Request) {
	items, err := s.store.ListAIOpsIncidentReports(r.Context(), r.URL.Query().Get("assetId"), 40)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}
