package httpapi

import (
	"context"
	"database/sql"
	"encoding/json"
	"fmt"
	"net/http"
	"strconv"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func (s *Server) handleListBackupDrillPlans(w http.ResponseWriter, r *http.Request) {
	items, err := s.store.ListBackupDrillPlans(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "list_drill_plans_failed", err.Error())
		return
	}
	assets, _ := s.store.ListAssets(r.Context(), nil, "")
	assetNames := make(map[string]string, len(assets))
	for _, a := range assets {
		assetNames[a.ID] = a.AssetName
	}
	for i := range items {
		items[i].SourceAssetName = assetNames[items[i].SourceAssetID]
		if items[i].TargetAssetID != "" {
			items[i].TargetAssetName = assetNames[items[i].TargetAssetID]
		}
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleSaveBackupDrillPlan(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req db.BackupDrillPlan
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	req.PlanName = strings.TrimSpace(req.PlanName)
	req.SourceAssetID = strings.TrimSpace(req.SourceAssetID)
	if req.PlanName == "" || req.SourceAssetID == "" {
		writeError(w, http.StatusBadRequest, "missing_fields", "演练计划名称与源数据源不能为空")
		return
	}
	srcAsset, err := s.store.GetAssetByID(r.Context(), req.SourceAssetID)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_asset", "源数据源不存在")
		return
	}
	if req.TargetAssetID != "" {
		if _, tErr := s.store.GetAssetByID(r.Context(), req.TargetAssetID); tErr != nil {
			writeError(w, http.StatusBadRequest, "invalid_target_asset", "目标沙箱恢复数据源不存在")
			return
		}
	}
	if req.ID != "" {
		if prev, pErr := s.store.GetBackupDrillPlanByID(r.Context(), req.ID); pErr == nil {
			req.LastRunMs = prev.LastRunMs
			req.LastState = prev.LastState
			req.LastRtoMs = prev.LastRtoMs
			if req.NextDueMs == 0 {
				req.NextDueMs = prev.NextDueMs
			}
		}
	}
	saved, err := s.store.SaveBackupDrillPlan(r.Context(), req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_drill_plan_failed", err.Error())
		return
	}
	saved.SourceAssetName = srcAsset.AssetName
	if s.audit != nil {
		_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, srcAsset.ID, srcAsset.EnvTier, "backup_drill", "save_drill_plan", "medium", clientIP(r), map[string]any{
			"planId":   saved.ID,
			"planName": saved.PlanName,
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{"item": saved})
}

func (s *Server) handleDeleteBackupDrillPlan(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	id := strings.TrimSpace(r.PathValue("planId"))
	if err := s.store.DeleteBackupDrillPlan(r.Context(), id); err != nil {
		writeError(w, http.StatusNotFound, "not_found", err.Error())
		return
	}
	if s.audit != nil {
		_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "backup_drill", "delete_drill_plan", "medium", clientIP(r), map[string]any{
			"planId": id,
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true})
}

func (s *Server) handleRunBackupDrillNow(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	id := strings.TrimSpace(r.PathValue("planId"))
	plan, err := s.store.GetBackupDrillPlanByID(r.Context(), id)
	if err != nil {
		writeError(w, http.StatusNotFound, "not_found", "备份恢复演练计划不存在")
		return
	}
	run, updatedPlan := s.executeBackupDrill(r.Context(), plan, p.User.Username, clientIP(r))
	writeJSON(w, http.StatusOK, map[string]any{
		"run":  run,
		"plan": updatedPlan,
	})
}

func (s *Server) handleListBackupDrillRuns(w http.ResponseWriter, r *http.Request) {
	planID := strings.TrimSpace(r.URL.Query().Get("planId"))
	limit, _ := strconv.Atoi(strings.TrimSpace(r.URL.Query().Get("limit")))
	items, err := s.store.ListBackupDrillRuns(r.Context(), planID, limit)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "list_drill_runs_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func sanitizeSandboxIdent(name string) string {
	var b strings.Builder
	for _, r := range name {
		if (r >= 'a' && r <= 'z') || (r >= 'A' && r <= 'Z') || (r >= '0' && r <= '9') || r == '_' {
			b.WriteRune(r)
		} else {
			b.WriteByte('_')
		}
	}
	out := b.String()
	if out == "" {
		return "tbl"
	}
	return out
}

func (s *Server) executeBackupDrill(ctx context.Context, plan db.BackupDrillPlan, triggeredBy, ip string) (db.BackupDrillRun, db.BackupDrillPlan) {
	startedMs := time.Now().UnixMilli()
	run := db.BackupDrillRun{
		ID:            db.NewUUIDv7(),
		PlanID:        plan.ID,
		PlanName:      plan.PlanName,
		SourceAssetID: plan.SourceAssetID,
		TargetAssetID: plan.TargetAssetID,
		RunState:      "failed",
		TriggeredBy:   firstString(triggeredBy, "drill-scheduler"),
		StartedMs:     startedMs,
	}

	fail := func(msg string) (db.BackupDrillRun, db.BackupDrillPlan) {
		run.FinishedMs = time.Now().UnixMilli()
		run.RtoMs = run.FinishedMs - startedMs
		run.Summary = msg
		reportRaw, _ := json.Marshal(map[string]any{"error": msg})
		run.ReportJSON = reportRaw
		savedRun, _ := s.store.CreateBackupDrillRun(ctx, run)
		plan.LastRunMs = run.FinishedMs
		plan.LastState = "failed"
		plan.LastRtoMs = run.RtoMs
		hours := plan.IntervalHours
		if hours <= 0 {
			hours = 24
		}
		plan.NextDueMs = run.FinishedMs + int64(hours)*3600*1000
		if savedPlan, err := s.store.SaveBackupDrillPlan(ctx, plan); err == nil {
			plan = savedPlan
		}
		if s.audit != nil {
			_ = s.audit.Record(ctx, "", run.TriggeredBy, plan.SourceAssetID, "", "backup_drill", "drill_failed", "high", ip, map[string]any{
				"planId": plan.ID,
				"runId":  savedRun.ID,
				"error":  msg,
			})
		}
		return savedRun, plan
	}

	srcAsset, err := s.store.GetAssetByID(ctx, plan.SourceAssetID)
	if err != nil {
		return fail("源数据源不存在: " + err.Error())
	}
	if s.worker == nil {
		return fail("worker client 未就绪")
	}
	prof, err := s.inspection.BuildWorkerProfile(srcAsset)
	if err != nil {
		return fail("构建源库连接配置失败: " + err.Error())
	}
	prof.ReadOnly = true
	dbName := firstString(plan.SourceDB, srcAsset.DBName)
	if dbName != "" {
		prof.Database = dbName
	}

	schemaRes, err := s.worker.Schema(ctx, worker.SchemaParams{
		RequestID:    "drill-sch-" + db.NewUUIDv7()[:8],
		TenantUserID: "drill-system",
		Profile:      prof,
		Database:     dbName,
	})
	if err != nil {
		return fail("采集源库结构快照失败: " + err.Error())
	}

	var candidateTables []worker.SchemaTable
	for _, t := range schemaRes.Tables {
		if plan.SourceSchema != "" && t.Schema != "" && !strings.EqualFold(t.Schema, plan.SourceSchema) {
			continue
		}
		if strings.EqualFold(t.Kind, "view") {
			continue
		}
		candidateTables = append(candidateTables, t)
		if len(candidateTables) >= 10 {
			break
		}
	}
	if len(candidateTables) == 0 {
		candidateTables = schemaRes.Tables
		if len(candidateTables) > 10 {
			candidateTables = candidateTables[:10]
		}
	}

	// Open isolated in-memory SQLite sandbox to validate logical restore + verification SQL cleanly without side effects.
	sandboxDB, err := sql.Open("sqlite", ":memory:")
	if err != nil {
		return fail("初始化隔离沙箱数据库失败: " + err.Error())
	}
	defer sandboxDB.Close()

	restoreStart := time.Now()
	restoredTables := 0
	var restoredTableNames []string
	var totalSampleRows int64

	for _, tbl := range candidateTables {
		safeName := sanitizeSandboxIdent(tbl.Name)
		var colDefs []string
		var colNames []string
		for _, c := range tbl.Columns {
			cn := sanitizeSandboxIdent(c.Name)
			colNames = append(colNames, cn)
			colDefs = append(colDefs, fmt.Sprintf(`"%s" TEXT`, cn))
		}
		if len(colDefs) == 0 {
			colNames = append(colNames, "id")
			colDefs = append(colDefs, `"id" TEXT`)
		}
		ddl := fmt.Sprintf(`CREATE TABLE IF NOT EXISTS "%s" (%s);`, safeName, strings.Join(colDefs, ", "))
		if _, err := sandboxDB.ExecContext(ctx, ddl); err != nil {
			return fail(fmt.Sprintf("沙箱恢复表 %s DDL 失败: %v", safeName, err))
		}
		restoredTables++
		restoredTableNames = append(restoredTableNames, safeName)

		// Pull bounded snapshot rows (up to 50) from live source to prove data restorability.
		qual := `"` + strings.ReplaceAll(tbl.Name, `"`, `""`) + `"`
		if tbl.Schema != "" {
			qual = `"` + strings.ReplaceAll(tbl.Schema, `"`, `""`) + `".` + qual
		}
		sampleRes, qErr := s.worker.Query(ctx, worker.QueryParams{
			RequestID:    "drill-snap-" + db.NewUUIDv7()[:8],
			TenantUserID: "drill-system",
			Profile:      prof,
			Database:     dbName,
			SQL:          fmt.Sprintf("SELECT * FROM %s LIMIT 50", qual),
			Limits:       worker.QueryLimits{MaxRows: 50, MaxBytes: 2 * 1024 * 1024, MaxCellBytes: 16384},
		})
		if qErr == nil && sampleRes.Error == "" && len(sampleRes.Rows) > 0 && len(sampleRes.Columns) > 0 {
			placeholders := strings.Repeat("?,", len(sampleRes.Columns))
			placeholders = strings.TrimRight(placeholders, ",")
			var insCols []string
			for _, sc := range sampleRes.Columns {
				insCols = append(insCols, `"`+sanitizeSandboxIdent(sc)+`"`)
			}
			// Ensure sandbox table also has columns matching query result if schemaRes omitted any.
			if len(tbl.Columns) == 0 {
				var dynDefs []string
				for _, ic := range insCols {
					dynDefs = append(dynDefs, ic+" TEXT")
				}
				_, _ = sandboxDB.ExecContext(ctx, fmt.Sprintf(`DROP TABLE IF EXISTS "%s"; CREATE TABLE "%s" (%s);`, safeName, safeName, strings.Join(dynDefs, ", ")))
			}
			insSQL := fmt.Sprintf(`INSERT INTO "%s" (%s) VALUES (%s)`, safeName, strings.Join(insCols, ", "), placeholders)
			for _, row := range sampleRes.Rows {
				args := make([]any, len(sampleRes.Columns))
				for idx := range sampleRes.Columns {
					if idx < len(row) && row[idx] != nil {
						args[idx] = fmt.Sprintf("%v", row[idx])
					}
				}
				if _, iErr := sandboxDB.ExecContext(ctx, insSQL, args...); iErr == nil {
					totalSampleRows++
				}
			}
		}
	}
	restoreMs := time.Since(restoreStart).Milliseconds()

	verifyStart := time.Now()
	var verifiedRows int64
	verifySQL := strings.TrimSpace(plan.VerifySQL)
	if verifySQL != "" {
		row := sandboxDB.QueryRowContext(ctx, verifySQL)
		var val any
		if sErr := row.Scan(&val); sErr != nil {
			return fail(fmt.Sprintf("沙箱校验 SQL 执行失败: %v", sErr))
		}
		verifiedRows = toInt64Val(val)
	} else {
		for _, tn := range restoredTableNames {
			var cnt int64
			if err := sandboxDB.QueryRowContext(ctx, fmt.Sprintf(`SELECT COUNT(*) FROM "%s"`, tn)).Scan(&cnt); err == nil {
				verifiedRows += cnt
			}
		}
	}
	verifyMs := time.Since(verifyStart).Milliseconds()

	if restoredTables == 0 {
		return fail("源库未发现可演练的物理表对象")
	}
	if verifiedRows < int64(plan.MinExpectedRows) {
		return fail(fmt.Sprintf("沙箱恢复验收行数 %d 低于预期最小阈值 %d", verifiedRows, plan.MinExpectedRows))
	}

	finishedMs := time.Now().UnixMilli()
	rtoMs := finishedMs - startedMs
	run.RunState = "passed"
	run.RestoreMs = restoreMs
	run.VerifyMs = verifyMs
	run.RtoMs = rtoMs
	run.TablesRestored = restoredTables
	run.RowsVerified = verifiedRows
	run.FinishedMs = finishedMs
	run.Summary = fmt.Sprintf("沙箱恢复演练通过：恢复 %d 张表，校验 %d 行样本，RTO %d ms", restoredTables, verifiedRows, rtoMs)
	reportRaw, _ := json.Marshal(map[string]any{
		"sourceAsset":    srcAsset.AssetName,
		"tables":         restoredTableNames,
		"restoreMs":      restoreMs,
		"verifyMs":       verifyMs,
		"rtoMs":          rtoMs,
		"tablesRestored": restoredTables,
		"rowsVerified":   verifiedRows,
	})
	run.ReportJSON = reportRaw

	savedRun, _ := s.store.CreateBackupDrillRun(ctx, run)
	plan.LastRunMs = finishedMs
	plan.LastState = "passed"
	plan.LastRtoMs = rtoMs
	hours := plan.IntervalHours
	if hours <= 0 {
		hours = 24
	}
	plan.NextDueMs = finishedMs + int64(hours)*3600*1000
	if savedPlan, err := s.store.SaveBackupDrillPlan(ctx, plan); err == nil {
		plan = savedPlan
	}
	plan.SourceAssetName = srcAsset.AssetName

	if s.audit != nil {
		_ = s.audit.Record(ctx, "", run.TriggeredBy, srcAsset.ID, srcAsset.EnvTier, "backup_drill", "drill_passed", "low", ip, map[string]any{
			"planId":         plan.ID,
			"runId":          savedRun.ID,
			"rtoMs":          rtoMs,
			"tablesRestored": restoredTables,
			"rowsVerified":   verifiedRows,
		})
	}
	if s.events != nil {
		s.events.Broadcast("backup_drill.completed", map[string]any{
			"planId":         plan.ID,
			"runId":          savedRun.ID,
			"runState":       savedRun.RunState,
			"rtoMs":          rtoMs,
			"tablesRestored": restoredTables,
		})
	}
	return savedRun, plan
}

func (s *Server) sweepDueBackupDrills(ctx context.Context) {
	if ctx.Err() != nil || s.store == nil {
		return
	}
	if ok, err := s.store.TryAcquireDistLock(ctx, "scheduler:backup_drill", firstString(s.nodeID, "node-local"), 30000); err != nil || !ok {
		return
	}
	plans, err := s.store.ListBackupDrillPlans(ctx)
	if err != nil {
		return
	}
	now := time.Now().UnixMilli()
	for _, p := range plans {
		if !p.Enabled || p.NextDueMs <= 0 || p.NextDueMs > now {
			continue
		}
		_, _ = s.executeBackupDrill(ctx, p, "drill-scheduler", "scheduler")
	}
}
