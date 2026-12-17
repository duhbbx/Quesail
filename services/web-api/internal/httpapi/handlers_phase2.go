package httpapi

import (
	"context"
	"fmt"
	"net/http"
	"regexp"
	"sort"
	"strconv"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/notify"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/ticket"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

// ---------------- Ticket DML Snapshots ----------------

func (s *Server) handleListTicketSnapshots(w http.ResponseWriter, r *http.Request) {
	p, ok := rbac.FromContext(r.Context())
	if !ok || p == nil {
		writeError(w, http.StatusUnauthorized, "unauthorized", "未登录或会话已失效")
		return
	}
	ticketID := r.PathValue("ticketId")
	tkt, err := s.store.GetTicketByID(r.Context(), ticketID)
	if err != nil {
		writeError(w, http.StatusNotFound, "ticket_not_found", "工单不存在")
		return
	}
	if tkt.AssetID != "" {
		if asset, aErr := s.store.GetAssetByID(r.Context(), tkt.AssetID); aErr == nil && asset.ID != "" {
			if allowed, _ := s.rbac.CanAccessAsset(r.Context(), p, asset, "", ""); !allowed {
				writeError(w, http.StatusForbidden, "forbidden", "无权查看该工单的数据快照")
				return
			}
		}
	}
	snaps, err := s.store.ListTicketDMLSnapshots(r.Context(), ticketID)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "list_snapshots_failed", err.Error())
		return
	}
	if snaps == nil {
		snaps = []db.TicketDMLSnapshot{}
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": snaps})
}

// ---------------- Multi-Environment Release Pipelines ----------------

func (s *Server) syncReleaseStages(ctx context.Context, rp *db.ReleasePipeline) {
	if rp == nil || len(rp.Stages) == 0 {
		return
	}
	changed := false
	for i := range rp.Stages {
		st := &rp.Stages[i]
		if st.TicketID == "" {
			continue
		}
		tkt, err := s.store.GetTicketByID(ctx, st.TicketID)
		if err != nil {
			continue
		}
		if st.TicketNo != tkt.TicketNo {
			st.TicketNo = tkt.TicketNo
			changed = true
		}
		var mapped string
		switch tkt.TicketState {
		case "succeeded":
			mapped = "succeeded"
		case "failed", "rejected", "cancelled":
			mapped = "failed"
		default:
			mapped = "active"
		}
		if st.StageState != mapped {
			st.StageState = mapped
			if mapped == "succeeded" || mapped == "failed" {
				st.ExecutedMs = tkt.UpdatedMs
			}
			changed = true
		}
		if mapped == "failed" && rp.ReleaseState == "running" {
			rp.ReleaseState = "failed"
			changed = true
		}
	}
	if changed {
		_, _ = s.store.UpsertReleasePipeline(ctx, *rp)
	}
}

func (s *Server) handleListReleases(w http.ResponseWriter, r *http.Request) {
	items, err := s.store.ListReleasePipelines(r.Context(), 100)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "list_releases_failed", err.Error())
		return
	}
	for i := range items {
		s.syncReleaseStages(r.Context(), &items[i])
	}
	if items == nil {
		items = []db.ReleasePipeline{}
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleGetRelease(w http.ResponseWriter, r *http.Request) {
	rp, err := s.store.GetReleasePipelineByID(r.Context(), r.PathValue("releaseId"))
	if err != nil {
		writeError(w, http.StatusNotFound, "release_not_found", "发布单不存在")
		return
	}
	s.syncReleaseStages(r.Context(), &rp)
	writeJSON(w, http.StatusOK, map[string]any{"release": rp})
}

func (s *Server) submitReleaseStageTicket(ctx context.Context, actor db.User, rp *db.ReleasePipeline, stageIdx int, clientIP string) error {
	if stageIdx < 0 || stageIdx >= len(rp.Stages) {
		return fmt.Errorf("无效发布阶段索引 %d", stageIdx)
	}
	st := &rp.Stages[stageIdx]
	asset, err := s.store.GetAssetByID(ctx, st.AssetID)
	if err != nil {
		return fmt.Errorf("阶段 %s 目标资产不存在: %w", st.StageName, err)
	}
	st.AssetName = asset.AssetName
	st.EnvTier = asset.EnvTier

	kind := firstString(rp.TicketKind, "sql_change")
	tktTitle := fmt.Sprintf("[%s · %s] %s", rp.ReleaseNo, firstString(st.StageName, asset.EnvTier), rp.Title)
	submitted, err := s.ticket.Submit(ctx, actor, ticket.SubmitRequest{
		TicketKind: kind,
		ProjectID:  asset.ProjectID,
		AssetID:    asset.ID,
		Title:      tktTitle,
		Payload: ticket.Payload{
			SQL:      rp.SQLScript,
			Database: firstString(st.Database, asset.DBName),
			Schema:   st.Schema,
		},
	}, clientIP)
	if err != nil {
		return err
	}
	st.TicketID = submitted.ID
	st.TicketNo = submitted.TicketNo
	st.StageState = "active"
	rp.CurStage = stageIdx
	return nil
}

func (s *Server) handleCreateRelease(w http.ResponseWriter, r *http.Request) {
	p, ok := rbac.FromContext(r.Context())
	if !ok || p == nil {
		writeError(w, http.StatusUnauthorized, "unauthorized", "未登录或会话已失效")
		return
	}
	var req struct {
		Title       string            `json:"title"`
		Description string            `json:"description"`
		TicketKind  string            `json:"ticketKind"`
		SQLScript   string            `json:"sqlScript"`
		Stages      []db.ReleaseStage `json:"stages"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.Title) == "" || strings.TrimSpace(req.SQLScript) == "" || len(req.Stages) == 0 {
		writeError(w, http.StatusBadRequest, "invalid_release", "发布标题、SQL 脚本与至少一个目标环境阶段不能为空")
		return
	}

	stages := make([]db.ReleaseStage, 0, len(req.Stages))
	for idx, st := range req.Stages {
		if strings.TrimSpace(st.AssetID) == "" {
			writeError(w, http.StatusBadRequest, "missing_stage_asset", "每个发布阶段都必须选择目标数据源资产")
			return
		}
		asset, err := s.store.GetAssetByID(r.Context(), st.AssetID)
		if err != nil {
			writeError(w, http.StatusBadRequest, "stage_asset_not_found", "目标数据源资产不存在: "+st.AssetID)
			return
		}
		if allowed, _ := s.rbac.CanAccessAsset(r.Context(), p, asset, st.Database, ""); !allowed {
			writeError(w, http.StatusForbidden, "forbidden", "无权在发布单中使用资产 "+asset.AssetName)
			return
		}
		stages = append(stages, db.ReleaseStage{
			StageIndex: idx,
			StageName:  firstString(strings.TrimSpace(st.StageName), strings.ToUpper(asset.EnvTier)+" · "+asset.AssetName),
			EnvTier:    asset.EnvTier,
			AssetID:    asset.ID,
			AssetName:  asset.AssetName,
			Database:   firstString(strings.TrimSpace(st.Database), asset.DBName),
			Schema:     strings.TrimSpace(st.Schema),
			StageState: "pending",
		})
	}

	rp := db.ReleasePipeline{
		ID:           db.NewUUIDv7(),
		ReleaseNo:    fmt.Sprintf("REL-%d", time.Now().Unix()%1000000),
		Title:        strings.TrimSpace(req.Title),
		Description:  strings.TrimSpace(req.Description),
		TicketKind:   firstString(strings.TrimSpace(req.TicketKind), "sql_change"),
		SQLScript:    req.SQLScript,
		Stages:       stages,
		CurStage:     0,
		ReleaseState: "running",
		CreatedBy:    p.User.Username,
	}

	if err := s.submitReleaseStageTicket(r.Context(), p.User, &rp, 0, clientIP(r)); err != nil {
		writeError(w, http.StatusBadRequest, "stage_submit_failed", err.Error())
		return
	}
	saved, err := s.store.UpsertReleasePipeline(r.Context(), rp)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_release_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusCreated, map[string]any{"release": saved})
}

func (s *Server) handleAdvanceRelease(w http.ResponseWriter, r *http.Request) {
	p, ok := rbac.FromContext(r.Context())
	if !ok || p == nil {
		writeError(w, http.StatusUnauthorized, "unauthorized", "未登录或会话已失效")
		return
	}
	rp, err := s.store.GetReleasePipelineByID(r.Context(), r.PathValue("releaseId"))
	if err != nil {
		writeError(w, http.StatusNotFound, "release_not_found", "发布单不存在")
		return
	}
	s.syncReleaseStages(r.Context(), &rp)
	if rp.ReleaseState != "running" {
		writeError(w, http.StatusBadRequest, "release_not_running", "当前发布单状态不允许推进: "+rp.ReleaseState)
		return
	}
	if rp.CurStage < 0 || rp.CurStage >= len(rp.Stages) {
		writeError(w, http.StatusBadRequest, "invalid_stage", "当前发布阶段无效")
		return
	}
	cur := rp.Stages[rp.CurStage]
	if cur.StageState != "succeeded" {
		writeError(w, http.StatusBadRequest, "stage_not_succeeded", "请先审批并执行完成当前阶段工单后再推进下一阶段")
		return
	}

	nextIdx := rp.CurStage + 1
	if nextIdx >= len(rp.Stages) {
		rp.ReleaseState = "completed"
		saved, err := s.store.UpsertReleasePipeline(r.Context(), rp)
		if err != nil {
			writeError(w, http.StatusInternalServerError, "save_release_failed", err.Error())
			return
		}
		writeJSON(w, http.StatusOK, map[string]any{"release": saved})
		return
	}

	if err := s.submitReleaseStageTicket(r.Context(), p.User, &rp, nextIdx, clientIP(r)); err != nil {
		writeError(w, http.StatusBadRequest, "stage_submit_failed", err.Error())
		return
	}
	saved, err := s.store.UpsertReleasePipeline(r.Context(), rp)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_release_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"release": saved})
}

func (s *Server) handleAbortRelease(w http.ResponseWriter, r *http.Request) {
	rp, err := s.store.GetReleasePipelineByID(r.Context(), r.PathValue("releaseId"))
	if err != nil {
		writeError(w, http.StatusNotFound, "release_not_found", "发布单不存在")
		return
	}
	rp.ReleaseState = "aborted"
	for i := range rp.Stages {
		if rp.Stages[i].StageState == "pending" {
			rp.Stages[i].StageState = "skipped"
		}
	}
	saved, err := s.store.UpsertReleasePipeline(r.Context(), rp)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_release_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"release": saved})
}

// ---------------- Schema Drift Checks ----------------

func (s *Server) handleListSchemaDrifts(w http.ResponseWriter, r *http.Request) {
	items, err := s.store.ListSchemaDriftChecks(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "list_drifts_failed", err.Error())
		return
	}
	if items == nil {
		items = []db.SchemaDriftCheck{}
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleSaveSchemaDrift(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req db.SchemaDriftCheck
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.Name) == "" || strings.TrimSpace(req.BaselineAssetID) == "" || strings.TrimSpace(req.TargetAssetID) == "" {
		writeError(w, http.StatusBadRequest, "invalid_drift_rule", "巡检名称、基准资产与目标资产不能为空")
		return
	}
	if p != nil {
		req.CreatedBy = p.User.Username
	}
	saved, err := s.store.UpsertSchemaDriftCheck(r.Context(), req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_drift_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"item": saved})
}

func (s *Server) handleDeleteSchemaDrift(w http.ResponseWriter, r *http.Request) {
	if err := s.store.DeleteSchemaDriftCheck(r.Context(), r.PathValue("driftId")); err != nil {
		writeError(w, http.StatusInternalServerError, "delete_drift_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true})
}

func compareSchemasForDrift(
	baseTables []worker.SchemaTable, baseSchemaFilter string,
	tgtTables []worker.SchemaTable, tgtSchemaFilter string,
) []db.SchemaDriftDiff {
	indexTables := func(tables []worker.SchemaTable, schemaFilter string) map[string]worker.SchemaTable {
		m := make(map[string]worker.SchemaTable)
		fLower := strings.ToLower(strings.TrimSpace(schemaFilter))
		for _, t := range tables {
			if strings.EqualFold(t.Kind, "view") {
				continue
			}
			if fLower != "" && !strings.EqualFold(t.Schema, fLower) {
				continue
			}
			m[strings.ToLower(t.Name)] = t
		}
		return m
	}

	bMap := indexTables(baseTables, baseSchemaFilter)
	tMap := indexTables(tgtTables, tgtSchemaFilter)

	var diffs []db.SchemaDriftDiff
	var baseNames []string
	for k := range bMap {
		baseNames = append(baseNames, k)
	}
	sort.Strings(baseNames)

	for _, tblKey := range baseNames {
		bt := bMap[tblKey]
		tt, ok := tMap[tblKey]
		if !ok {
			diffs = append(diffs, db.SchemaDriftDiff{
				Kind:        "missing_table",
				Table:       bt.Name,
				BaselineVal: fmt.Sprintf("%d 列", len(bt.Columns)),
				TargetVal:   "缺失",
				Detail:      fmt.Sprintf("目标环境缺少基准表 %s", bt.Name),
			})
			continue
		}
		bCols := make(map[string]worker.SchemaColumn, len(bt.Columns))
		tCols := make(map[string]worker.SchemaColumn, len(tt.Columns))
		for _, c := range bt.Columns {
			bCols[strings.ToLower(c.Name)] = c
		}
		for _, c := range tt.Columns {
			tCols[strings.ToLower(c.Name)] = c
		}
		for _, bc := range bt.Columns {
			tc, exists := tCols[strings.ToLower(bc.Name)]
			if !exists {
				diffs = append(diffs, db.SchemaDriftDiff{
					Kind:        "missing_column",
					Table:       bt.Name,
					Column:      bc.Name,
					BaselineVal: bc.Type,
					TargetVal:   "缺失",
					Detail:      fmt.Sprintf("表 %s 缺少列 %s (%s)", bt.Name, bc.Name, bc.Type),
				})
				continue
			}
			if !strings.EqualFold(strings.TrimSpace(bc.Type), strings.TrimSpace(tc.Type)) {
				diffs = append(diffs, db.SchemaDriftDiff{
					Kind:        "column_type_mismatch",
					Table:       bt.Name,
					Column:      bc.Name,
					BaselineVal: bc.Type,
					TargetVal:   tc.Type,
					Detail:      fmt.Sprintf("表 %s.%s 类型不一致: 基准 %s vs 目标 %s", bt.Name, bc.Name, bc.Type, tc.Type),
				})
			} else if bc.Nullable != tc.Nullable {
				diffs = append(diffs, db.SchemaDriftDiff{
					Kind:        "nullable_mismatch",
					Table:       bt.Name,
					Column:      bc.Name,
					BaselineVal: fmt.Sprintf("nullable=%v", bc.Nullable),
					TargetVal:   fmt.Sprintf("nullable=%v", tc.Nullable),
					Detail:      fmt.Sprintf("表 %s.%s 空值约束不一致", bt.Name, bc.Name),
				})
			}
		}
		for _, tc := range tt.Columns {
			if _, exists := bCols[strings.ToLower(tc.Name)]; !exists {
				diffs = append(diffs, db.SchemaDriftDiff{
					Kind:        "extra_column",
					Table:       bt.Name,
					Column:      tc.Name,
					BaselineVal: "无",
					TargetVal:   tc.Type,
					Detail:      fmt.Sprintf("目标表 %s 存在基准未定义的列 %s (%s)", bt.Name, tc.Name, tc.Type),
				})
			}
		}
	}

	var tgtNames []string
	for k := range tMap {
		if _, ok := bMap[k]; !ok {
			tgtNames = append(tgtNames, k)
		}
	}
	sort.Strings(tgtNames)
	for _, tblKey := range tgtNames {
		tt := tMap[tblKey]
		diffs = append(diffs, db.SchemaDriftDiff{
			Kind:        "extra_table",
			Table:       tt.Name,
			BaselineVal: "无",
			TargetVal:   fmt.Sprintf("%d 列", len(tt.Columns)),
			Detail:      fmt.Sprintf("目标环境存在额外表 %s（可能绕过工单私自建表）", tt.Name),
		})
	}
	return diffs
}

func (s *Server) handleRunSchemaDrift(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	dc, err := s.store.GetSchemaDriftCheckByID(r.Context(), r.PathValue("driftId"))
	if err != nil {
		writeError(w, http.StatusNotFound, "drift_not_found", "结构漂移巡检任务不存在")
		return
	}

	loadSchema := func(assetID, dbName string) (worker.SchemaResult, db.Asset, error) {
		a, err := s.store.GetAssetByID(r.Context(), assetID)
		if err != nil {
			return worker.SchemaResult{}, db.Asset{}, err
		}
		prof, err := s.inspection.BuildWorkerProfile(a)
		if err != nil {
			return worker.SchemaResult{}, a, err
		}
		res, err := s.worker.Schema(r.Context(), worker.SchemaParams{
			RequestID:    db.NewUUIDv7(),
			TenantUserID: p.User.ID,
			Profile:      prof,
			Database:     firstString(dbName, a.DBName),
			ForceRefresh: true,
		})
		return res, a, err
	}

	baseRes, baseAsset, err := loadSchema(dc.BaselineAssetID, dc.BaselineDB)
	if err != nil {
		_ = s.store.UpdateSchemaDriftResult(r.Context(), dc.ID, "error", 0, nil)
		writeError(w, http.StatusBadGateway, "baseline_schema_failed", enrichWorkerError(baseAsset, err))
		return
	}
	tgtRes, tgtAsset, err := loadSchema(dc.TargetAssetID, dc.TargetDB)
	if err != nil {
		_ = s.store.UpdateSchemaDriftResult(r.Context(), dc.ID, "error", 0, nil)
		writeError(w, http.StatusBadGateway, "target_schema_failed", enrichWorkerError(tgtAsset, err))
		return
	}

	diffs := compareSchemasForDrift(baseRes.Tables, dc.BaselineSchema, tgtRes.Tables, dc.TargetSchema)
	state := "clean"
	if len(diffs) > 0 {
		state = "drifted"
	}
	if err := s.store.UpdateSchemaDriftResult(r.Context(), dc.ID, state, len(diffs), diffs); err != nil {
		writeError(w, http.StatusInternalServerError, "update_drift_failed", err.Error())
		return
	}
	updated, _ := s.store.GetSchemaDriftCheckByID(r.Context(), dc.ID)

	if len(diffs) > 0 && dc.NotifyChannelID != "" {
		if ch, cErr := s.store.GetNotificationChannel(r.Context(), dc.NotifyChannelID); cErr == nil && ch.ID != "" {
			_ = notify.SendToChannel(r.Context(), s.store, ch, notify.EventPayload{
				EventKind: "schema_drift.detected",
				RefID:     dc.ID,
				Title:     fmt.Sprintf("结构漂移告警：%s（发现 %d 处差异）", dc.Name, len(diffs)),
				Summary:   fmt.Sprintf("基准 %s vs 目标 %s 存在 %d 处结构漂移，请及时核查。", baseAsset.AssetName, tgtAsset.AssetName, len(diffs)),
				Severity:  "warning",
				Fields: []notify.EventField{
					{Label: "首条差异", Value: diffs[0].Detail},
				},
			})
		}
	}

	writeJSON(w, http.StatusOK, map[string]any{"item": updated})
}

// ---------------- Data Archive & Throttled Cleanup ----------------

var safeSQLIdentRe = regexp.MustCompile(`^[A-Za-z_][A-Za-z0-9_]*$`)

func (s *Server) handleListDataArchives(w http.ResponseWriter, r *http.Request) {
	items, err := s.store.ListDataArchiveJobs(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "list_archives_failed", err.Error())
		return
	}
	if items == nil {
		items = []db.DataArchiveJob{}
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleSaveDataArchive(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req db.DataArchiveJob
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.Name) == "" ||
		strings.TrimSpace(req.AssetID) == "" ||
		!safeSQLIdentRe.MatchString(strings.TrimSpace(req.SourceTable)) ||
		!safeSQLIdentRe.MatchString(strings.TrimSpace(req.TargetTable)) ||
		!safeSQLIdentRe.MatchString(strings.TrimSpace(req.TimeColumn)) {
		writeError(w, http.StatusBadRequest, "invalid_archive_job", "请填写有效的任务名称、源表名、目标表名和时间列名（仅支持标准标识符）")
		return
	}
	if strings.Contains(req.ExtraWhere, ";") {
		writeError(w, http.StatusBadRequest, "invalid_extra_where", "附加 WHERE 条件不允许包含分号")
		return
	}
	if p != nil {
		req.CreatedBy = p.User.Username
	}
	saved, err := s.store.UpsertDataArchiveJob(r.Context(), req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_archive_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"item": saved})
}

func (s *Server) handleDeleteDataArchive(w http.ResponseWriter, r *http.Request) {
	if err := s.store.DeleteDataArchiveJob(r.Context(), r.PathValue("jobId")); err != nil {
		writeError(w, http.StatusInternalServerError, "delete_archive_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true})
}

func quoteArchiveQual(schema, table, driverKey string) string {
	quoteOne := func(ident string) string {
		trimmed := strings.TrimSpace(ident)
		d := strings.ToLower(strings.TrimSpace(driverKey))
		if strings.Contains(d, "mysql") || strings.Contains(d, "maria") || strings.Contains(d, "tidb") {
			return "`" + strings.ReplaceAll(trimmed, "`", "``") + "`"
		}
		return `"` + strings.ReplaceAll(trimmed, `"`, `""`) + `"`
	}
	if strings.TrimSpace(schema) != "" {
		return quoteOne(schema) + "." + quoteOne(table)
	}
	return quoteOne(table)
}

func (s *Server) handleRunDataArchive(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		DryRun bool `json:"dryRun"`
	}
	_ = decodeJSON(r, &req)

	job, err := s.store.GetDataArchiveJobByID(r.Context(), r.PathValue("jobId"))
	if err != nil {
		writeError(w, http.StatusNotFound, "archive_not_found", "数据归档任务不存在")
		return
	}
	asset, err := s.store.GetAssetByID(r.Context(), job.AssetID)
	if err != nil {
		writeError(w, http.StatusNotFound, "asset_not_found", "关联数据源不存在")
		return
	}
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	prof.Database = firstString(job.DatabaseName, asset.DBName)

	srcQual := quoteArchiveQual(job.SchemaName, job.SourceTable, asset.DriverKey)
	dstQual := quoteArchiveQual(job.SchemaName, job.TargetTable, asset.DriverKey)
	colQuoted := quoteArchiveQual("", job.TimeColumn, asset.DriverKey)
	cutoffStr := time.Now().AddDate(0, 0, -job.RetainDays).Format("2006-01-02 15:04:05")

	whereCond := fmt.Sprintf("%s < '%s'", colQuoted, cutoffStr)
	if strings.TrimSpace(job.ExtraWhere) != "" {
		whereCond = fmt.Sprintf("(%s) AND (%s)", whereCond, strings.TrimSpace(job.ExtraWhere))
	}

	countSQL := fmt.Sprintf("SELECT COUNT(*) AS cnt FROM %s WHERE %s", srcQual, whereCond)
	cntRes, err := s.worker.Query(r.Context(), worker.QueryParams{
		RequestID:    db.NewUUIDv7(),
		TenantUserID: p.User.ID,
		Profile:      prof,
		Database:     prof.Database,
		SQL:          countSQL,
		TicketExec:   true,
		Limits:       worker.QueryLimits{MaxRows: 1, MaxBytes: 1024 * 1024, MaxCellBytes: 4096},
	})
	if err != nil || cntRes.Error != "" {
		msg := cntRes.Error
		if err != nil {
			msg = enrichWorkerError(asset, err)
		}
		_ = s.store.UpdateDataArchiveResult(r.Context(), job.ID, "failed", 0, 0, msg)
		writeError(w, http.StatusBadGateway, "archive_count_failed", msg)
		return
	}

	var matched int64
	if len(cntRes.Rows) > 0 && len(cntRes.Rows[0]) > 0 {
		matched, _ = strconv.ParseInt(strings.TrimSpace(fmt.Sprint(cntRes.Rows[0][0])), 10, 64)
	}

	if req.DryRun || matched == 0 {
		state := "dry_run"
		if !req.DryRun {
			state = "succeeded"
		}
		_ = s.store.UpdateDataArchiveResult(r.Context(), job.ID, state, matched, 0, "")
		updated, _ := s.store.GetDataArchiveJobByID(r.Context(), job.ID)
		writeJSON(w, http.StatusOK, map[string]any{"item": updated, "matchedRows": matched, "dryRun": req.DryRun})
		return
	}

	batchSize := job.BatchSize
	if batchSize <= 0 || batchSize > 5000 {
		batchSize = 500
	}
	sleepDur := time.Duration(job.SleepMs) * time.Millisecond
	if sleepDur > 2*time.Second {
		sleepDur = 2 * time.Second
	}

	dLower := strings.ToLower(asset.DriverKey)
	isPG := strings.Contains(dLower, "postgres") || dLower == "pg" || strings.Contains(dLower, "kingbase") || strings.Contains(dLower, "opengauss") || strings.Contains(dLower, "vastbase")
	isOraOrDM := strings.Contains(dLower, "oracle") || strings.Contains(dLower, "dameng") || dLower == "dm" || dLower == "dm8"

	var totalArchived, totalDeleted int64
	const maxBatches = 10

	for batch := 0; batch < maxBatches; batch++ {
		var insSQL, delSQL string
		if isOraOrDM {
			insSQL = fmt.Sprintf("INSERT INTO %s SELECT * FROM %s WHERE %s AND ROWNUM <= %d", dstQual, srcQual, whereCond, batchSize)
			delSQL = fmt.Sprintf("DELETE FROM %s WHERE %s AND ROWNUM <= %d", srcQual, whereCond, batchSize)
		} else {
			insSQL = fmt.Sprintf("INSERT INTO %s SELECT * FROM %s WHERE %s LIMIT %d", dstQual, srcQual, whereCond, batchSize)
			if isPG {
				delSQL = fmt.Sprintf("DELETE FROM %s WHERE ctid IN (SELECT ctid FROM %s WHERE %s LIMIT %d)", srcQual, srcQual, whereCond, batchSize)
			} else {
				delSQL = fmt.Sprintf("DELETE FROM %s WHERE %s LIMIT %d", srcQual, whereCond, batchSize)
			}
		}

		insRes, iErr := s.worker.Query(r.Context(), worker.QueryParams{
			RequestID:    db.NewUUIDv7(),
			TenantUserID: p.User.ID,
			Profile:      prof,
			Database:     prof.Database,
			SQL:          insSQL,
			TicketExec:   true,
			Limits:       worker.QueryLimits{MaxRows: 1, MaxBytes: 1024 * 1024, MaxCellBytes: 4096},
		})
		if iErr != nil || insRes.Error != "" {
			msg := insRes.Error
			if iErr != nil {
				msg = enrichWorkerError(asset, iErr)
			}
			_ = s.store.UpdateDataArchiveResult(r.Context(), job.ID, "failed", totalArchived, totalDeleted, msg)
			writeError(w, http.StatusBadGateway, "archive_insert_failed", msg)
			return
		}
		affected := insRes.AffectedRows
		if affected <= 0 && matched > totalArchived {
			affected = int64(batchSize)
			if matched-totalArchived < affected {
				affected = matched - totalArchived
			}
		}
		totalArchived += affected

		if job.DeleteSource && affected > 0 {
			delRes, dErr := s.worker.Query(r.Context(), worker.QueryParams{
				RequestID:    db.NewUUIDv7(),
				TenantUserID: p.User.ID,
				Profile:      prof,
				Database:     prof.Database,
				SQL:          delSQL,
				TicketExec:   true,
				Limits:       worker.QueryLimits{MaxRows: 1, MaxBytes: 1024 * 1024, MaxCellBytes: 4096},
			})
			if dErr != nil || delRes.Error != "" {
				msg := delRes.Error
				if dErr != nil {
					msg = enrichWorkerError(asset, dErr)
				}
				_ = s.store.UpdateDataArchiveResult(r.Context(), job.ID, "failed", totalArchived, totalDeleted, msg)
				writeError(w, http.StatusBadGateway, "archive_delete_failed", msg)
				return
			}
			delAff := delRes.AffectedRows
			if delAff <= 0 {
				delAff = affected
			}
			totalDeleted += delAff
		}

		if affected < int64(batchSize) || totalArchived >= matched {
			break
		}
		if sleepDur > 0 {
			select {
			case <-r.Context().Done():
				break
			case <-time.After(sleepDur):
			}
		}
	}

	_ = s.store.UpdateDataArchiveResult(r.Context(), job.ID, "succeeded", totalArchived, totalDeleted, "")
	updated, _ := s.store.GetDataArchiveJobByID(r.Context(), job.ID)
	writeJSON(w, http.StatusOK, map[string]any{"item": updated, "matchedRows": matched, "dryRun": false})
}
