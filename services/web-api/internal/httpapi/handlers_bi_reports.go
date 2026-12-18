package httpapi

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"regexp"
	"strconv"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

// ReportParamDef describes one typed {{param}} template parameter for a Mini BI report.
type ReportParamDef struct {
	Name         string   `json:"name"`
	Label        string   `json:"label,omitempty"`
	Kind         string   `json:"kind"` // text | number | date | select
	DefaultValue string   `json:"defaultValue,omitempty"`
	Options      []string `json:"options,omitempty"`
	Required     bool     `json:"required,omitempty"`
}

var (
	reBIParamPlaceholder = regexp.MustCompile(`\{\{\s*([a-zA-Z0-9_]+)\s*\}\}`)
	reDateValue          = regexp.MustCompile(`^\d{4}-\d{2}-\d{2}([ T]\d{2}:\d{2}(:\d{2})?)?$`)
)

func (s *Server) handleListBIReports(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	items, err := s.store.ListBIReports(r.Context(), p.User.ID)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "list_reports_failed", err.Error())
		return
	}
	assets, _ := s.store.ListAssets(r.Context(), nil, "")
	assetNames := make(map[string]string, len(assets))
	for _, a := range assets {
		assetNames[a.ID] = a.AssetName
	}
	for i := range items {
		items[i].AssetName = assetNames[items[i].AssetID]
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleSaveBIReport(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req db.BIReport
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	req.ReportName = strings.TrimSpace(req.ReportName)
	req.AssetID = strings.TrimSpace(req.AssetID)
	req.SQLText = strings.TrimSpace(req.SQLText)
	if req.ReportName == "" || req.AssetID == "" || req.SQLText == "" {
		writeError(w, http.StatusBadRequest, "missing_fields", "报表名称、数据源与查询 SQL 不能为空")
		return
	}
	if isWriteStatement(req.SQLText) {
		writeError(w, http.StatusForbidden, "report_write_forbidden", "轻报表看板仅支持只读查询 SQL")
		return
	}
	asset, ok := s.loadAuthorizedAssetScope(w, r, req.AssetID, req.DatabaseName, req.SchemaName, "")
	if !ok {
		return
	}
	if req.ID != "" {
		prev, err := s.store.GetBIReportByID(r.Context(), req.ID)
		if err == nil {
			if !p.IsSuperAdmin && prev.CreatedBy != p.User.ID {
				writeError(w, http.StatusForbidden, "forbidden", "仅创建人或管理员可修改该报表")
				return
			}
			req.CreatedBy = prev.CreatedBy
			if req.ShareToken == "" {
				req.ShareToken = prev.ShareToken
			}
		}
	}
	if req.CreatedBy == "" {
		req.CreatedBy = p.User.ID
	}
	saved, err := s.store.SaveBIReport(r.Context(), req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_report_failed", err.Error())
		return
	}
	saved.AssetName = asset.AssetName
	if s.audit != nil {
		_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, asset.ID, asset.EnvTier, "bi_report", "save_report", "low", clientIP(r), map[string]any{
			"reportId":   saved.ID,
			"reportName": saved.ReportName,
			"isShared":   saved.IsShared,
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{"item": saved})
}

func (s *Server) handleDeleteBIReport(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	id := strings.TrimSpace(r.PathValue("reportId"))
	existing, err := s.store.GetBIReportByID(r.Context(), id)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "轻报表不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "delete_report_failed", err.Error())
		return
	}
	if !p.IsSuperAdmin && existing.CreatedBy != p.User.ID {
		writeError(w, http.StatusForbidden, "forbidden", "仅创建人或管理员可删除该报表")
		return
	}
	if err := s.store.DeleteBIReport(r.Context(), id); err != nil {
		writeError(w, http.StatusInternalServerError, "delete_report_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true})
}

func (s *Server) handleRunBIReport(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	id := strings.TrimSpace(r.PathValue("reportId"))
	report, err := s.store.GetBIReportByID(r.Context(), id)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "轻报表不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "load_report_failed", err.Error())
		return
	}
	if !p.IsSuperAdmin && report.CreatedBy != p.User.ID && !report.IsShared {
		writeError(w, http.StatusForbidden, "forbidden", "无权执行该报表")
		return
	}
	var req struct {
		Params map[string]any `json:"params"`
	}
	if r.ContentLength != 0 {
		_ = decodeJSON(r, &req)
	}
	asset, ok := s.loadAuthorizedAssetScope(w, r, report.AssetID, report.DatabaseName, report.SchemaName, "")
	if !ok {
		return
	}
	res, status, errMsg := s.executeBIReportQuery(r.Context(), p, report, asset, req.Params, clientIP(r))
	if status != http.StatusOK {
		writeError(w, status, "run_report_failed", errMsg)
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleGetSharedBIReport(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	tok := strings.TrimSpace(r.PathValue("shareToken"))
	report, err := s.store.GetBIReportByShareToken(r.Context(), tok)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "分享的轻报表不存在或已关闭分享")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "load_report_failed", err.Error())
		return
	}
	asset, ok := s.loadAuthorizedAssetScope(w, r, report.AssetID, report.DatabaseName, report.SchemaName, "")
	if !ok {
		return
	}
	report.AssetName = asset.AssetName
	var params map[string]any
	if rawParams := r.URL.Query().Get("params"); strings.TrimSpace(rawParams) != "" {
		_ = json.Unmarshal([]byte(rawParams), &params)
	}
	result, status, errMsg := s.executeBIReportQuery(r.Context(), p, report, asset, params, clientIP(r))
	if status != http.StatusOK {
		writeError(w, status, "run_report_failed", errMsg)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"report": report,
		"result": result,
	})
}

func (s *Server) executeBIReportQuery(ctx context.Context, p *rbac.Principal, report db.BIReport, asset db.Asset, paramVals map[string]any, ip string) (map[string]any, int, string) {
	if isWriteStatement(report.SQLText) {
		return nil, http.StatusForbidden, "轻报表仅允许执行只读查询"
	}
	var defs []ReportParamDef
	if len(report.ParamsJSON) > 0 {
		_ = json.Unmarshal(report.ParamsJSON, &defs)
	}
	renderedSQL, err := renderParameterizedSQL(report.SQLText, defs, paramVals)
	if err != nil {
		return nil, http.StatusBadRequest, err.Error()
	}
	if isWriteStatement(renderedSQL) {
		return nil, http.StatusForbidden, "参数渲染后的语句包含写入操作，已被安全拦截"
	}
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		return nil, http.StatusInternalServerError, err.Error()
	}
	prof.ReadOnly = true
	if report.DatabaseName != "" {
		prof.Database = report.DatabaseName
	}
	qRes, err := s.worker.Query(ctx, worker.QueryParams{
		RequestID:    "bi-" + db.NewUUIDv7()[:8],
		TenantUserID: p.User.ID,
		Profile:      prof,
		Database:     firstString(report.DatabaseName, asset.DBName),
		Schema:       report.SchemaName,
		SQL:          renderedSQL,
		TicketExec:   false,
		Limits:       worker.QueryLimits{MaxRows: 2000, MaxBytes: 8 * 1024 * 1024, MaxCellBytes: 32768},
	})
	if err != nil {
		return nil, http.StatusBadGateway, err.Error()
	}
	if strings.TrimSpace(qRes.Error) != "" {
		return nil, http.StatusBadRequest, qRes.Error
	}
	maskedRows, maskCount, maskedCols, _ := s.applyDynamicMasking(ctx, p, asset, firstString(report.DatabaseName, asset.DBName), report.SchemaName, qRes.Columns, qRes.Rows)
	qRes.Rows = maskedRows
	if s.audit != nil {
		_ = s.audit.Record(ctx, p.User.ID, p.User.Username, asset.ID, asset.EnvTier, "bi_report", "run_report", "low", ip, map[string]any{
			"reportId":  report.ID,
			"rows":      len(maskedRows),
			"maskCount": maskCount,
		})
	}
	return map[string]any{
		"reportId":      report.ID,
		"renderedSql":   renderedSQL,
		"columns":       qRes.Columns,
		"columnTypes":   qRes.ColumnTypes,
		"rows":          qRes.Rows,
		"elapsedMs":     qRes.ElapsedMs,
		"truncated":     qRes.Truncated,
		"maskedColumns": maskedCols,
		"maskCount":     maskCount,
	}, http.StatusOK, ""
}

func renderParameterizedSQL(sqlText string, defs []ReportParamDef, supplied map[string]any) (string, error) {
	defMap := make(map[string]ReportParamDef, len(defs))
	for _, d := range defs {
		defMap[strings.TrimSpace(d.Name)] = d
	}
	var bindErr error
	rendered := reBIParamPlaceholder.ReplaceAllStringFunc(sqlText, func(match string) string {
		if bindErr != nil {
			return match
		}
		sub := reBIParamPlaceholder.FindStringSubmatch(match)
		if len(sub) != 2 {
			return match
		}
		name := sub[1]
		def, hasDef := defMap[name]
		rawVal, ok := supplied[name]
		strVal := ""
		if ok && rawVal != nil {
			strVal = strings.TrimSpace(fmt.Sprintf("%v", rawVal))
		} else if hasDef {
			strVal = strings.TrimSpace(def.DefaultValue)
		}
		if strVal == "" {
			if hasDef && def.Required {
				bindErr = fmt.Errorf("缺少必填报表参数 {{%s}}", name)
				return match
			}
			return "NULL"
		}
		kind := "text"
		if hasDef && def.Kind != "" {
			kind = strings.ToLower(strings.TrimSpace(def.Kind))
		}
		switch kind {
		case "number":
			if _, err := strconv.ParseFloat(strVal, 64); err != nil {
				bindErr = fmt.Errorf("报表参数 {{%s}} 必须是有效数字", name)
				return match
			}
			return strVal
		case "date":
			if !reDateValue.MatchString(strVal) {
				bindErr = fmt.Errorf("报表参数 {{%s}} 必须是合法日期格式 (YYYY-MM-DD)", name)
				return match
			}
			return "'" + strings.ReplaceAll(strVal, "'", "''") + "'"
		default:
			return "'" + strings.ReplaceAll(strVal, "'", "''") + "'"
		}
	})
	if bindErr != nil {
		return "", bindErr
	}
	return rendered, nil
}
