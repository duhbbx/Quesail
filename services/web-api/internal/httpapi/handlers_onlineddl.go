package httpapi

import (
	"context"
	"errors"
	"fmt"
	"net/http"
	"strconv"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/onlineddl"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func (s *Server) handleOnlineDDLTools(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{
		"tools": onlineddl.DetectTools("", ""),
	})
}

func (s *Server) handleAnalyzeOnlineDDL(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		AssetID  string            `json:"assetId"`
		Database string            `json:"database"`
		SQL      string            `json:"sql"`
		Tool     string            `json:"tool"`
		Options  onlineddl.Options `json:"options"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	parsed, err := onlineddl.ParseAlterSQL(req.SQL)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_ddl", err.Error())
		return
	}
	asset, ok := s.loadAuthorizedAsset(w, r, req.AssetID, firstString(req.Database, parsed.Database), parsed.Table)
	if !ok {
		return
	}
	targetDB := firstString(firstString(req.Database, parsed.Database), asset.DBName)
	parsed.Database = targetDB

	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}

	rowsEst, dataBytes, indexBytes, hasPK := s.queryOnlineDDLTableStats(r.Context(), p.User.ID, asset, prof, targetDB, parsed.Table)
	avail := onlineddl.DetectTools("", "")
	analysis := onlineddl.EvaluateLockRisk(asset.DriverKey, parsed, rowsEst, dataBytes, indexBytes, hasPK, avail)

	previewTool := firstString(strings.TrimSpace(req.Tool), analysis.RecommendedTool)
	if previewTool == "native_online" {
		analysis.CmdPreview = analysis.NativeSQL
	} else {
		_, preview := onlineddl.BuildCommandPreview(
			previewTool, "",
			firstString(asset.Host, "127.0.0.1"), asset.Port,
			firstString(asset.Username, "dba"), "***",
			targetDB, parsed.Table, parsed.AlterSpec,
			req.Options,
		)
		analysis.CmdPreview = preview
	}

	writeJSON(w, http.StatusOK, map[string]any{
		"analysis": analysis,
		"tools":    avail,
	})
}

func (s *Server) queryOnlineDDLTableStats(
	ctx context.Context,
	userID string,
	asset db.Asset,
	prof worker.Profile,
	targetDB string,
	table string,
) (rowsEst, dataBytes, indexBytes int64, hasPK bool) {
	hasPK = true
	if s.worker == nil || !safeIdentRe.MatchString(table) {
		return 0, 0, 0, true
	}
	profRO := prof
	profRO.ReadOnly = true
	d := strings.ToLower(asset.DriverKey)

	switch {
	case strings.Contains(d, "mysql") || strings.Contains(d, "mariadb") || strings.Contains(d, "tidb"):
		dbFilter := strings.ReplaceAll(firstString(targetDB, asset.DBName), "'", "''")
		tblFilter := strings.ReplaceAll(table, "'", "''")
		statSQL := fmt.Sprintf(
			"SELECT COALESCE(TABLE_ROWS, 0), COALESCE(DATA_LENGTH, 0), COALESCE(INDEX_LENGTH, 0) FROM information_schema.TABLES WHERE TABLE_SCHEMA = '%s' AND TABLE_NAME = '%s' LIMIT 1",
			dbFilter, tblFilter,
		)
		if qRes, err := s.worker.Query(ctx, worker.QueryParams{
			RequestID: db.NewUUIDv7(), TenantUserID: userID, Profile: profRO, Database: targetDB, SQL: statSQL,
			Limits: worker.QueryLimits{MaxRows: 5, MaxBytes: 64 * 1024, MaxCellBytes: 1024},
		}); err == nil && len(qRes.Rows) > 0 && len(qRes.Rows[0]) >= 3 {
			rowsEst = parseAnyInt64(qRes.Rows[0][0])
			dataBytes = parseAnyInt64(qRes.Rows[0][1])
			indexBytes = parseAnyInt64(qRes.Rows[0][2])
		}
		pkSQL := fmt.Sprintf(
			"SELECT COUNT(*) FROM information_schema.TABLE_CONSTRAINTS WHERE TABLE_SCHEMA = '%s' AND TABLE_NAME = '%s' AND CONSTRAINT_TYPE IN ('PRIMARY KEY', 'UNIQUE')",
			dbFilter, tblFilter,
		)
		if qRes, err := s.worker.Query(ctx, worker.QueryParams{
			RequestID: db.NewUUIDv7(), TenantUserID: userID, Profile: profRO, Database: targetDB, SQL: pkSQL,
			Limits: worker.QueryLimits{MaxRows: 5, MaxBytes: 64 * 1024, MaxCellBytes: 1024},
		}); err == nil && len(qRes.Rows) > 0 && len(qRes.Rows[0]) >= 1 {
			hasPK = parseAnyInt64(qRes.Rows[0][0]) > 0
		}
	case strings.Contains(d, "postgres"):
		tblFilter := strings.ReplaceAll(table, "'", "''")
		statSQL := fmt.Sprintf(
			"SELECT COALESCE(c.reltuples::bigint, 0), COALESCE(pg_relation_size(c.oid), 0), COALESCE(pg_indexes_size(c.oid), 0) FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace WHERE c.relname = '%s' ORDER BY (n.nspname = 'public') DESC LIMIT 1",
			tblFilter,
		)
		if qRes, err := s.worker.Query(ctx, worker.QueryParams{
			RequestID: db.NewUUIDv7(), TenantUserID: userID, Profile: profRO, Database: targetDB, SQL: statSQL,
			Limits: worker.QueryLimits{MaxRows: 5, MaxBytes: 64 * 1024, MaxCellBytes: 1024},
		}); err == nil && len(qRes.Rows) > 0 && len(qRes.Rows[0]) >= 3 {
			rowsEst = parseAnyInt64(qRes.Rows[0][0])
			dataBytes = parseAnyInt64(qRes.Rows[0][1])
			indexBytes = parseAnyInt64(qRes.Rows[0][2])
		}
	}
	return rowsEst, dataBytes, indexBytes, hasPK
}

func parseAnyInt64(v any) int64 {
	switch t := v.(type) {
	case int64:
		return t
	case int:
		return int64(t)
	case float64:
		return int64(t)
	case string:
		n, _ := strconv.ParseInt(strings.TrimSpace(t), 10, 64)
		return n
	default:
		n, _ := strconv.ParseInt(strings.TrimSpace(fmt.Sprintf("%v", v)), 10, 64)
		return n
	}
}

func (s *Server) handleListOnlineDDLJobs(w http.ResponseWriter, r *http.Request) {
	limit, offset := parseLimitOffset(r, 50)
	items, err := s.store.ListOnlineDDLJobs(r.Context(), r.URL.Query().Get("assetId"), limit, offset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleGetOnlineDDLJob(w http.ResponseWriter, r *http.Request) {
	job, err := s.store.GetOnlineDDLJob(r.Context(), r.PathValue("jobId"))
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "无锁 DDL 任务不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"job": job})
}

func (s *Server) handleStartOnlineDDLJob(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		AssetID  string            `json:"assetId"`
		Database string            `json:"database"`
		TicketID string            `json:"ticketId"`
		AlterSQL string            `json:"alterSql"`
		DDLTool  string            `json:"ddlTool"`
		Options  onlineddl.Options `json:"options"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	parsed, err := onlineddl.ParseAlterSQL(req.AlterSQL)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_ddl", err.Error())
		return
	}
	targetDB := firstString(req.Database, parsed.Database)
	asset, ok := s.loadAuthorizedAsset(w, r, req.AssetID, targetDB, parsed.Table)
	if !ok {
		return
	}

	envPol, _ := s.store.GetEnvPolicy(r.Context(), asset.EnvTier)
	ticketID := strings.TrimSpace(req.TicketID)
	approvedByTicket := false
	if ticketID != "" {
		tkt, tErr := s.store.GetTicketByID(r.Context(), ticketID)
		if tErr != nil || tkt.AssetID != asset.ID || tkt.TicketState != "approved" {
			writeError(w, http.StatusBadRequest, "invalid_ticket", "关联工单不存在、未审批通过或不属于当前数据源")
			return
		}
		approvedByTicket = true
	}

	if !approvedByTicket {
		bgSess, hasBG := s.activeBreakGlassFor(r.Context(), p.User.ID, asset.ID, firstString(targetDB, asset.DBName), "", "ddl")
		if !hasBG {
			if asset.ReadOnly {
				writeError(w, http.StatusForbidden, "asset_readonly", "只读数据源禁止直接执行结构变更，请提交变更工单审批执行")
				return
			}
			if envPol.RequireTicket || !envPol.AllowDirectDDL {
				writeError(w, http.StatusForbidden, "ticket_required", "当前环境要求先提交 DDL 变更工单并审批通过后，方可执行无锁 DDL 变更")
				return
			}
			canDDL, errCode, errMsg := s.rbac.CanDirectDDLAssetScope(r.Context(), p, asset, firstString(targetDB, asset.DBName), "")
			if !canDDL {
				writeError(w, http.StatusForbidden, errCode, errMsg)
				return
			}
		} else {
			_ = bgSess
		}
	}

	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	if s.onlineDDL == nil {
		writeError(w, http.StatusServiceUnavailable, "onlineddl_unavailable", "无锁 DDL 执行引擎未初始化")
		return
	}
	job, err := s.onlineDDL.StartJob(r.Context(), onlineddl.StartRequest{
		TicketID:  ticketID,
		Asset:     asset,
		Profile:   prof,
		Database:  firstString(targetDB, asset.DBName),
		AlterSQL:  req.AlterSQL,
		DDLTool:   req.DDLTool,
		Options:   req.Options,
		ActorName: p.User.Username,
		ActorID:   p.User.ID,
	})
	if err != nil {
		writeError(w, http.StatusBadRequest, "onlineddl_start_failed", err.Error())
		return
	}

	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, asset.ID, asset.EnvTier, "governance", "online_ddl_start", "high", clientIP(r), map[string]any{
		"jobId":    job.ID,
		"tool":     job.DDLTool,
		"database": job.DatabaseName,
		"table":    job.TableName,
		"ticketId": ticketID,
	})
	writeJSON(w, http.StatusCreated, map[string]any{"job": job})
}

func (s *Server) handleControlOnlineDDLJob(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	id := r.PathValue("jobId")
	job, err := s.store.GetOnlineDDLJob(r.Context(), id)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "无锁 DDL 任务不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	isAllowed := p.IsSuperAdmin || p.HasCapability("ticket:execute") || job.CreatedBy == p.User.Username
	if !isAllowed {
		writeError(w, http.StatusForbidden, "forbidden", "无权控制该无锁 DDL 任务")
		return
	}
	var req struct {
		Action string `json:"action"` // throttle | no-throttle | cutover | abort | update-chunk
		Value  string `json:"value"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if s.onlineDDL == nil {
		writeError(w, http.StatusServiceUnavailable, "onlineddl_unavailable", "无锁 DDL 执行引擎未初始化")
		return
	}
	updated, err := s.onlineDDL.ControlJob(r.Context(), id, req.Action, req.Value)
	if err != nil {
		writeError(w, http.StatusBadRequest, "control_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, job.AssetID, "", "governance", "online_ddl_control_"+req.Action, "high", clientIP(r), map[string]any{
		"jobId": id,
		"value": req.Value,
	})
	writeJSON(w, http.StatusOK, map[string]any{"job": updated})
}
