package httpapi

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"strings"
	"sync"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

type migrationHub struct {
	mu   sync.RWMutex
	subs map[string][]chan db.MigrationJob
}

func newMigrationHub() *migrationHub {
	return &migrationHub{
		subs: make(map[string][]chan db.MigrationJob),
	}
}

func (h *migrationHub) subscribe(jobID string) (chan db.MigrationJob, func()) {
	ch := make(chan db.MigrationJob, 16)
	h.mu.Lock()
	h.subs[jobID] = append(h.subs[jobID], ch)
	h.mu.Unlock()
	unsub := func() {
		h.mu.Lock()
		list := h.subs[jobID]
		for i, c := range list {
			if c == ch {
				h.subs[jobID] = append(list[:i], list[i+1:]...)
				close(ch)
				break
			}
		}
		if len(h.subs[jobID]) == 0 {
			delete(h.subs, jobID)
		}
		h.mu.Unlock()
	}
	return ch, unsub
}

func (h *migrationHub) publish(job db.MigrationJob) {
	h.mu.RLock()
	list := h.subs[job.ID]
	for _, ch := range list {
		select {
		case ch <- job:
		default:
		}
	}
	h.mu.RUnlock()
}

func mapColumnTypeForTarget(srcType, targetDriver string) string {
	t := strings.ToUpper(strings.TrimSpace(srcType))
	d := strings.ToLower(targetDriver)
	if t == "" {
		t = "VARCHAR(255)"
	}
	switch {
	case strings.Contains(d, "oracle") || strings.Contains(d, "dm") || strings.Contains(d, "yashan"):
		if strings.Contains(t, "BIGINT") || strings.Contains(t, "INT8") {
			return "NUMBER(19)"
		}
		if strings.Contains(t, "INT") {
			return "NUMBER(10)"
		}
		if strings.Contains(t, "TEXT") || strings.Contains(t, "JSON") {
			return "CLOB"
		}
		if strings.Contains(t, "TIMESTAMP") {
			return "TIMESTAMP"
		}
		if strings.Contains(t, "VARCHAR") {
			return strings.ReplaceAll(t, "VARCHAR", "VARCHAR2")
		}
		return t
	case strings.Contains(d, "mysql") || strings.Contains(d, "mariadb") || strings.Contains(d, "oceanbase") && !strings.Contains(d, "oracle"):
		if strings.Contains(t, "TIMESTAMPTZ") {
			return "DATETIME"
		}
		if strings.Contains(t, "JSONB") {
			return "JSON"
		}
		return t
	case strings.Contains(d, "postgres") || strings.Contains(d, "kingbase") || strings.Contains(d, "opengauss"):
		if strings.Contains(t, "DATETIME") {
			return "TIMESTAMP"
		}
		if strings.Contains(t, "VARCHAR2") {
			return strings.ReplaceAll(t, "VARCHAR2", "VARCHAR")
		}
		return t
	default:
		return t
	}
}

func formatSQLLiteral(v any) string {
	if v == nil {
		return "NULL"
	}
	switch val := v.(type) {
	case bool:
		if val {
			return "1"
		}
		return "0"
	case float64, float32, int, int64, int32:
		return fmt.Sprintf("%v", val)
	default:
		s := strings.ReplaceAll(fmt.Sprintf("%v", val), "'", "''")
		return "'" + s + "'"
	}
}

func (s *Server) handleListMigrations(w http.ResponseWriter, r *http.Request) {
	items, err := s.store.ListMigrationJobs(r.Context(), 50)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleGetMigration(w http.ResponseWriter, r *http.Request) {
	job, err := s.store.GetMigrationJob(r.Context(), r.PathValue("jobId"))
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "迁移任务不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"job": job})
}

func (s *Server) handleCreateMigration(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req struct {
		JobName       string              `json:"jobName"`
		SourceAssetID string              `json:"sourceAssetId"`
		TargetAssetID string              `json:"targetAssetId"`
		SourceDB      string              `json:"sourceDb"`
		TargetDB      string              `json:"targetDb"`
		Tables        []string            `json:"tables"`
		Options       db.MigrationOptions `json:"options"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if len(req.Tables) == 0 {
		writeError(w, http.StatusBadRequest, "missing_tables", "请至少选择一张要迁移的表")
		return
	}
	if len(req.Tables) > 30 {
		req.Tables = req.Tables[:30]
	}
	srcAsset, ok := s.loadAuthorizedAsset(w, r, req.SourceAssetID, req.SourceDB, "")
	if !ok {
		return
	}
	tgtAsset, ok := s.loadAuthorizedAsset(w, r, req.TargetAssetID, req.TargetDB, "")
	if !ok {
		return
	}
	if req.Options.MaxRowsPerTbl <= 0 || req.Options.MaxRowsPerTbl > 2000 {
		req.Options.MaxRowsPerTbl = 500
	}
	dryRunForced := false
	if (tgtAsset.EnvTier == "prod" || tgtAsset.ReadOnly) && !req.Options.DryRun {
		req.Options.DryRun = true
		dryRunForced = true
	}

	initLog := fmt.Sprintf("[%s] 任务创建：%s (%s) -> %s (%s)，共 %d 张表",
		time.Now().Format("15:04:05"), srcAsset.AssetName, srcAsset.DriverKey, tgtAsset.AssetName, tgtAsset.DriverKey, len(req.Tables))
	logs := []string{initLog}
	if dryRunForced {
		logs = append(logs, fmt.Sprintf("[%s] 目标库为 %s/只读环境，已强制开启 Dry-Run 仅生成迁移 SQL（可转审批工单执行）", time.Now().Format("15:04:05"), tgtAsset.EnvTier))
	}

	job := db.MigrationJob{
		ID:            db.NewUUIDv7(),
		JobName:       firstString(strings.TrimSpace(req.JobName), fmt.Sprintf("迁移 %s -> %s", srcAsset.AssetName, tgtAsset.AssetName)),
		SourceAssetID: srcAsset.ID,
		TargetAssetID: tgtAsset.ID,
		SourceDB:      firstString(req.SourceDB, srcAsset.DBName),
		TargetDB:      firstString(req.TargetDB, tgtAsset.DBName),
		Tables:        req.Tables,
		Options:       req.Options,
		JobState:      "running",
		TotalTables:   len(req.Tables),
		Logs:          logs,
		CreatedBy:     actor.User.Username,
	}
	saved, err := s.store.UpsertMigrationJob(r.Context(), job)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "create_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, tgtAsset.ID, tgtAsset.EnvTier, "migration", "start_job", riskForSQL(!req.Options.DryRun, tgtAsset.EnvTier), clientIP(r), map[string]any{"jobId": saved.ID, "tables": len(req.Tables)})

	go s.runMigrationJob(saved, srcAsset, tgtAsset, actor.User.ID)
	writeJSON(w, http.StatusCreated, map[string]any{"job": saved})
}

func (s *Server) runMigrationJob(job db.MigrationJob, srcAsset, tgtAsset db.Asset, tenantUserID string) {
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Minute)
	defer cancel()

	appendLog := func(line string) {
		job.Logs = append(job.Logs, fmt.Sprintf("[%s] %s", time.Now().Format("15:04:05"), line))
	}
	flush := func() {
		saved, err := s.store.UpsertMigrationJob(ctx, job)
		if err == nil {
			job = saved
		}
		if s.migHub != nil {
			s.migHub.publish(job)
		}
		if s.events != nil {
			s.events.Broadcast("migration.progress", job)
		}
	}

	srcProf, err := s.inspection.BuildWorkerProfile(srcAsset)
	if err != nil {
		job.JobState = "failed"
		job.ErrorMsg = err.Error()
		appendLog("解密源库凭据失败: " + err.Error())
		flush()
		return
	}
	tgtProf, err := s.inspection.BuildWorkerProfile(tgtAsset)
	if err != nil {
		job.JobState = "failed"
		job.ErrorMsg = err.Error()
		appendLog("解密目标库凭据失败: " + err.Error())
		flush()
		return
	}

	var allSQL []string
	var deferredIdxFK []string

	for idx, fullTable := range job.Tables {
		schemaName := "public"
		tableName := fullTable
		if parts := strings.SplitN(fullTable, ".", 2); len(parts) == 2 {
			schemaName = parts[0]
			tableName = parts[1]
		}
		appendLog(fmt.Sprintf("阶段 1/3 · 解析表结构 %s.%s", schemaName, tableName))

		detail, err := s.worker.TableDetail(ctx, worker.TableDetailParams{
			RequestID:    db.NewUUIDv7(),
			TenantUserID: tenantUserID,
			Profile:      srcProf,
			Database:     job.SourceDB,
			Schema:       schemaName,
			Table:        tableName,
		})
		if err != nil {
			appendLog(fmt.Sprintf("跳过 %s（获取结构失败: %v）", fullTable, err))
			job.DoneTables = idx + 1
			job.ProgressPct = ((idx + 1) * 100) / maxInt(job.TotalTables, 1)
			flush()
			continue
		}

		var cols []struct {
			Name       string `json:"name"`
			Type       string `json:"type"`
			Nullable   bool   `json:"nullable"`
			PrimaryKey bool   `json:"primaryKey"`
		}
		_ = json.Unmarshal(detail.Columns, &cols)

		if job.Options.IncludeDDL && len(cols) > 0 {
			var colDefs []string
			var pks []string
			for _, col := range cols {
				nullSql := ""
				if !col.Nullable {
					nullSql = " NOT NULL"
				}
				colDefs = append(colDefs, fmt.Sprintf("  %s %s%s", col.Name, mapColumnTypeForTarget(col.Type, tgtAsset.DriverKey), nullSql))
				if col.PrimaryKey {
					pks = append(pks, col.Name)
				}
			}
			if len(pks) > 0 {
				colDefs = append(colDefs, fmt.Sprintf("  PRIMARY KEY (%s)", strings.Join(pks, ", ")))
			}
			createDDL := fmt.Sprintf("CREATE TABLE IF NOT EXISTS %s (\n%s\n);", tableName, strings.Join(colDefs, ",\n"))
			allSQL = append(allSQL, createDDL)
			if !job.Options.DryRun {
				_, qErr := s.worker.Query(ctx, worker.QueryParams{
					RequestID: db.NewUUIDv7(), TenantUserID: tenantUserID, Profile: tgtProf, Database: job.TargetDB, SQL: createDDL, TicketExec: true,
					Limits: worker.QueryLimits{MaxRows: 10, MaxBytes: 1024 * 1024, MaxCellBytes: 65536},
				})
				if qErr != nil {
					appendLog(fmt.Sprintf("DDL 执行提示 (%s): %v", tableName, qErr))
				}
			}
		}

		// Collect secondary indexes / FKs to execute AFTER data import
		var objsMap struct {
			Indexes []struct {
				Name    string   `json:"name"`
				Unique  bool     `json:"unique"`
				Columns []string `json:"columns"`
			} `json:"indexes"`
			ForeignKeys []struct {
				Name       string   `json:"name"`
				Columns    []string `json:"columns"`
				RefTable   string   `json:"refTable"`
				RefColumns []string `json:"refColumns"`
			} `json:"foreignKeys"`
		}
		_ = json.Unmarshal(detail.Objects, &objsMap)
		for _, ix := range objsMap.Indexes {
			if len(ix.Columns) == 0 {
				continue
			}
			uq := ""
			if ix.Unique {
				uq = "UNIQUE "
			}
			stmt := fmt.Sprintf("CREATE %sINDEX %s ON %s (%s);", uq, ix.Name, tableName, strings.Join(ix.Columns, ", "))
			if job.Options.DeferIndexesFK {
				deferredIdxFK = append(deferredIdxFK, stmt)
			} else {
				allSQL = append(allSQL, stmt)
			}
		}
		for _, fk := range objsMap.ForeignKeys {
			if len(fk.Columns) == 0 || fk.RefTable == "" {
				continue
			}
			stmt := fmt.Sprintf("ALTER TABLE %s ADD CONSTRAINT %s FOREIGN KEY (%s) REFERENCES %s (%s);",
				tableName, firstString(fk.Name, "fk_"+tableName), strings.Join(fk.Columns, ", "), fk.RefTable, strings.Join(fk.RefColumns, ", "))
			if job.Options.DeferIndexesFK {
				deferredIdxFK = append(deferredIdxFK, stmt)
			} else {
				allSQL = append(allSQL, stmt)
			}
		}

		if job.Options.IncludeData {
			appendLog(fmt.Sprintf("阶段 2/3 · 抽取表数据 %s (上限 %d 行)", tableName, job.Options.MaxRowsPerTbl))
			td, tdErr := s.worker.TableData(ctx, worker.TableDataParams{
				RequestID: db.NewUUIDv7(), TenantUserID: tenantUserID, Profile: srcProf, Database: job.SourceDB, Schema: schemaName, Table: tableName,
				PageSize: job.Options.MaxRowsPerTbl, Offset: 0,
			})
			if tdErr != nil {
				appendLog(fmt.Sprintf("读取数据失败 (%s): %v", tableName, tdErr))
			} else if len(td.Rows) > 0 && len(td.Columns) > 0 {
				job.TotalRows += int64(len(td.Rows))
				colList := strings.Join(td.Columns, ", ")
				var insertBatch []string
				for _, r := range td.Rows {
					var vals []string
					for _, cell := range r {
						vals = append(vals, formatSQLLiteral(cell))
					}
					insertBatch = append(insertBatch, fmt.Sprintf("INSERT INTO %s (%s) VALUES (%s);", tableName, colList, strings.Join(vals, ", ")))
				}
				allSQL = append(allSQL, insertBatch...)
				if !job.Options.DryRun {
					chunkSize := 50
					for start := 0; start < len(insertBatch); start += chunkSize {
						end := start + chunkSize
						if end > len(insertBatch) {
							end = len(insertBatch)
						}
						batchSQL := strings.Join(insertBatch[start:end], "\n")
						if _, qErr := s.worker.Query(ctx, worker.QueryParams{
							RequestID: db.NewUUIDv7(), TenantUserID: tenantUserID, Profile: tgtProf, Database: job.TargetDB, SQL: batchSQL, TicketExec: true,
							Limits: worker.QueryLimits{MaxRows: 10, MaxBytes: 1024 * 1024, MaxCellBytes: 65536},
						}); qErr != nil {
							appendLog(fmt.Sprintf("数据写入警告 (%s): %v", tableName, qErr))
							break
						}
					}
				}
				job.MigratedRows += int64(len(td.Rows))
				appendLog(fmt.Sprintf("已完成 %s：%d 行", tableName, len(td.Rows)))
			}
		}

		job.DoneTables = idx + 1
		job.ProgressPct = ((idx + 1) * 90) / maxInt(job.TotalTables, 1)
		flush()
	}

	if len(deferredIdxFK) > 0 {
		appendLog(fmt.Sprintf("阶段 3/3 · 数据导入完成，开始执行延迟二级索引与外键 (%d 条)", len(deferredIdxFK)))
		allSQL = append(allSQL, "-- [Phase 3] 延迟执行的二级索引与外键约束")
		allSQL = append(allSQL, deferredIdxFK...)
		if !job.Options.DryRun {
			for _, stmt := range deferredIdxFK {
				if _, qErr := s.worker.Query(ctx, worker.QueryParams{
					RequestID: db.NewUUIDv7(), TenantUserID: tenantUserID, Profile: tgtProf, Database: job.TargetDB, SQL: stmt, TicketExec: true,
					Limits: worker.QueryLimits{MaxRows: 10, MaxBytes: 1024 * 1024, MaxCellBytes: 65536},
				}); qErr != nil {
					appendLog("后置索引/外键执行警告: " + qErr.Error())
				}
			}
		}
	}

	job.GeneratedSQL = strings.Join(allSQL, "\n")
	if job.GeneratedSQL == "" {
		job.GeneratedSQL = "-- 未生成迁移 SQL（所选表可能无结构或无数据）"
	}
	job.ProgressPct = 100
	job.JobState = "completed"
	appendLog(fmt.Sprintf("迁移完成：表 %d/%d，迁移行数 %d", job.DoneTables, job.TotalTables, job.MigratedRows))
	flush()
}

func (s *Server) handleMigrationEventsSSE(w http.ResponseWriter, r *http.Request) {
	jobID := r.PathValue("jobId")
	cur, err := s.store.GetMigrationJob(r.Context(), jobID)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "迁移任务不存在")
		return
	}
	flusher, ok := w.(http.Flusher)
	if !ok {
		writeError(w, http.StatusInternalServerError, "sse_unsupported", "不支持 SSE 推送")
		return
	}
	w.Header().Set("Content-Type", "text/event-stream")
	w.Header().Set("Cache-Control", "no-cache")
	w.Header().Set("Connection", "keep-alive")

	sendJob := func(ev string, j db.MigrationJob) {
		b, _ := json.Marshal(j)
		_, _ = w.Write([]byte("event: " + ev + "\ndata: " + string(b) + "\n\n"))
		flusher.Flush()
	}

	ch, unsub := s.migHub.subscribe(jobID)
	defer unsub()

	sendJob("progress", cur)
	if cur.JobState == "completed" || cur.JobState == "failed" {
		sendJob("done", cur)
		return
	}

	for {
		select {
		case <-r.Context().Done():
			return
		case upd, ok := <-ch:
			if !ok {
				return
			}
			sendJob("progress", upd)
			if upd.JobState == "completed" || upd.JobState == "failed" {
				sendJob("done", upd)
				return
			}
		}
	}
}

func maxInt(a, b int) int {
	if a > b {
		return a
	}
	return b
}
