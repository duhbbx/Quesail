package httpapi

import (
	"encoding/json"
	"errors"
	"io"
	"net/http"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func (s *Server) handleWorkbenchSchema(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	database := r.URL.Query().Get("database")
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), database, "")
	if !ok {
		return
	}
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	schemaRes, err := s.worker.Schema(r.Context(), worker.SchemaParams{
		RequestID:    db.NewUUIDv7(),
		TenantUserID: p.User.ID,
		Profile:      prof,
		Database:     firstString(database, asset.DBName),
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_schema_failed", err.Error())
		return
	}
	// Filter tables against Layer 2 member table wildcards for non-superadmin users.
	if !p.IsSuperAdmin && len(schemaRes.Tables) > 0 {
		filtered := make([]worker.SchemaTable, 0, len(schemaRes.Tables))
		for _, tbl := range schemaRes.Tables {
			okTbl, _ := s.rbac.CanAccessAsset(r.Context(), p, asset, firstString(database, asset.DBName), tbl.Name)
			if okTbl {
				filtered = append(filtered, tbl)
			}
		}
		schemaRes.Tables = filtered
	}
	writeJSON(w, http.StatusOK, schemaRes)
}

func (s *Server) handleWorkbenchCatalog(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		RequestID string              `json:"requestId"`
		Database  string              `json:"database"`
		Node      *worker.CatalogNode `json:"node"`
	}
	if err := decodeJSON(r, &req); err != nil && !errors.Is(err, io.EOF) {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	dbName := req.Database
	if dbName == "" && req.Node != nil {
		dbName = req.Node.Database
	}
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), dbName, "")
	if !ok {
		return
	}
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	if dbName != "" {
		prof.Database = dbName
	}
	reqID := firstString(strings.TrimSpace(req.RequestID), db.NewUUIDv7())
	catRes, err := s.worker.Catalog(r.Context(), worker.CatalogParams{
		RequestID:    reqID,
		TenantUserID: p.User.ID,
		Profile:      prof,
		Node:         req.Node,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_catalog_failed", err.Error())
		return
	}
	if !p.IsSuperAdmin && len(catRes.Nodes) > 0 {
		filtered := make([]worker.CatalogNode, 0, len(catRes.Nodes))
		for _, node := range catRes.Nodes {
			if node.Kind == "table" || node.Kind == "view" || node.Kind == "materializedView" {
				nodeDB := firstString(node.Database, firstString(dbName, asset.DBName))
				nodeObj := firstString(node.Object, node.Name)
				allowed, _ := s.rbac.CanAccessAsset(r.Context(), p, asset, nodeDB, nodeObj)
				if !allowed {
					continue
				}
			}
			filtered = append(filtered, node)
		}
		catRes.Nodes = filtered
	}
	writeJSON(w, http.StatusOK, catRes)
}

func (s *Server) handleWorkbenchTableDetail(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		RequestID string `json:"requestId"`
		Database  string `json:"database"`
		Schema    string `json:"schema"`
		Table     string `json:"table"`
		Kind      string `json:"kind"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.Table) == "" {
		writeError(w, http.StatusBadRequest, "missing_table", "表名不能为空")
		return
	}
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), req.Database, req.Table)
	if !ok {
		return
	}
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	res, err := s.worker.TableDetail(r.Context(), worker.TableDetailParams{
		RequestID:    firstString(strings.TrimSpace(req.RequestID), db.NewUUIDv7()),
		TenantUserID: p.User.ID,
		Profile:      prof,
		Database:     firstString(req.Database, asset.DBName),
		Schema:       req.Schema,
		Table:        req.Table,
		Kind:         req.Kind,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_table_detail_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchTableDDLPreview(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Database string          `json:"database"`
		Before   json.RawMessage `json:"before"`
		After    json.RawMessage `json:"after"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), req.Database, "")
	if !ok {
		return
	}
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	if req.Database != "" {
		prof.Database = req.Database
	}
	res, err := s.worker.TableDDLPreview(r.Context(), worker.TableDDLPreviewParams{
		Profile: prof,
		Before:  req.Before,
		After:   req.After,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_ddl_preview_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchObjectSource(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		RequestID string             `json:"requestId"`
		Database  string             `json:"database"`
		Node      worker.CatalogNode `json:"node"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	dbName := firstString(req.Database, req.Node.Database)
	tableCheck := ""
	if req.Node.Kind == "table" || req.Node.Kind == "view" || req.Node.Kind == "materializedView" {
		tableCheck = firstString(req.Node.Object, req.Node.Name)
	}
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), dbName, tableCheck)
	if !ok {
		return
	}
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	if dbName != "" {
		prof.Database = dbName
	}
	res, err := s.worker.ObjectSource(r.Context(), worker.ObjectSourceParams{
		RequestID:    firstString(strings.TrimSpace(req.RequestID), db.NewUUIDv7()),
		TenantUserID: p.User.ID,
		Profile:      prof,
		Node:         req.Node,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_object_source_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchTableData(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		RequestID        string          `json:"requestId"`
		Database         string          `json:"database"`
		Schema           string          `json:"schema"`
		Table            string          `json:"table"`
		Kind             string          `json:"kind"`
		PageSize         int             `json:"pageSize"`
		Offset           int             `json:"offset"`
		FilterExpression string          `json:"filterExpression"`
		Filters          json.RawMessage `json:"filters"`
		Order            json.RawMessage `json:"order"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.Table) == "" {
		writeError(w, http.StatusBadRequest, "missing_table", "表名不能为空")
		return
	}
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), req.Database, req.Table)
	if !ok {
		return
	}
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	pageSize := req.PageSize
	if pageSize <= 0 || pageSize > 5000 {
		pageSize = 200
	}
	offset := req.Offset
	if offset < 0 {
		offset = 0
	}
	tdRes, err := s.worker.TableData(r.Context(), worker.TableDataParams{
		RequestID:        firstString(strings.TrimSpace(req.RequestID), db.NewUUIDv7()),
		TenantUserID:     p.User.ID,
		Profile:          prof,
		Database:         firstString(req.Database, asset.DBName),
		Schema:           req.Schema,
		Table:            req.Table,
		Kind:             req.Kind,
		PageSize:         pageSize,
		Offset:           offset,
		FilterExpression: req.FilterExpression,
		Filters:          req.Filters,
		Order:            req.Order,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_table_data_failed", err.Error())
		return
	}

	maskedRows, maskedCount := rbac.MaskQueryRows(tdRes.Columns, tdRes.Rows, p.MaskingRules)
	tdRes.Rows = maskedRows
	if maskedCount > 0 && !p.IsSuperAdmin {
		tdRes.Editable = false
		tdRes.ReadOnlyReason = "当前角色存在字段脱敏策略，禁止直接行内编辑"
	}

	writeJSON(w, http.StatusOK, struct {
		worker.TableDataResult
		MaskedCount int `json:"maskedCount"`
	}{
		TableDataResult: tdRes,
		MaskedCount:     maskedCount,
	})
}

func (s *Server) handleWorkbenchTableDataCommit(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		RequestID   string          `json:"requestId"`
		Database    string          `json:"database"`
		Schema      string          `json:"schema"`
		Table       string          `json:"table"`
		Kind        string          `json:"kind"`
		PreviewOnly bool            `json:"previewOnly"`
		Changes     json.RawMessage `json:"changes"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.Table) == "" {
		writeError(w, http.StatusBadRequest, "missing_table", "表名不能为空")
		return
	}
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), req.Database, req.Table)
	if !ok {
		return
	}
	envPol, _ := s.store.GetEnvPolicy(r.Context(), asset.EnvTier)
	if !req.PreviewOnly {
		if asset.ReadOnly || envPol.RequireTicket {
			writeError(w, http.StatusForbidden, "ticket_required", "当前环境或数据源配置要求写操作通过审批工单执行")
			return
		}
		if !p.HasCapability("query:write_direct") {
			writeError(w, http.StatusForbidden, "write_forbidden", "当前角色无权直接提交数据变更，请提交变更工单")
			return
		}
	}
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	if !req.PreviewOnly {
		prof.ReadOnly = false
	} else {
		prof.ReadOnly = true
	}

	dbName := firstString(req.Database, asset.DBName)
	res, err := s.worker.DataCommit(r.Context(), worker.DataCommitParams{
		RequestID:    firstString(strings.TrimSpace(req.RequestID), db.NewUUIDv7()),
		TenantUserID: p.User.ID,
		Profile:      prof,
		Database:     dbName,
		Schema:       req.Schema,
		Table:        req.Table,
		Kind:         req.Kind,
		PreviewOnly:  req.PreviewOnly,
		Changes:      req.Changes,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_data_commit_failed", err.Error())
		return
	}
	if !req.PreviewOnly {
		_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, asset.ID, asset.EnvTier, "query", "workbench_data_commit", riskForSQL(true, asset.EnvTier), clientIP(r), map[string]any{
			"database":   dbName,
			"schema":     req.Schema,
			"table":      req.Table,
			"inserted":   res.Inserted,
			"updated":    res.Updated,
			"deleted":    res.Deleted,
			"rolledBack": res.RolledBack,
		})
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchExplain(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		RequestID string `json:"requestId"`
		Database  string `json:"database"`
		Schema    string `json:"schema"`
		SQL       string `json:"sql"`
		Analyze   bool   `json:"analyze"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.SQL) == "" {
		writeError(w, http.StatusBadRequest, "empty_sql", "SQL 语句不能为空")
		return
	}
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), req.Database, "")
	if !ok {
		return
	}
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	prof.ReadOnly = true
	res, err := s.worker.Explain(r.Context(), worker.ExplainParams{
		RequestID:    firstString(strings.TrimSpace(req.RequestID), db.NewUUIDv7()),
		TenantUserID: p.User.ID,
		Profile:      prof,
		Database:     firstString(req.Database, asset.DBName),
		Schema:       req.Schema,
		SQL:          req.SQL,
		Analyze:      req.Analyze,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_explain_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchFormatSQL(w http.ResponseWriter, r *http.Request) {
	var req struct {
		SQL string `json:"sql"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.SQL) == "" {
		writeError(w, http.StatusBadRequest, "empty_sql", "SQL 语句不能为空")
		return
	}
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	res, err := s.worker.FormatSQL(r.Context(), worker.FormatSQLParams{
		Driver: asset.DriverKey,
		SQL:    req.SQL,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_format_sql_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchDiagnoseSQL(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Database string `json:"database"`
		Schema   string `json:"schema"`
		SQL      string `json:"sql"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), req.Database, "")
	if !ok {
		return
	}
	res, err := s.worker.DiagnoseSQL(r.Context(), worker.DiagnoseSQLParams{
		Driver:   asset.DriverKey,
		Database: firstString(req.Database, asset.DBName),
		Schema:   req.Schema,
		SQL:      req.SQL,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_diagnose_sql_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchPostAction(w http.ResponseWriter, r *http.Request) {
	assetID := r.PathValue("assetId")
	action := r.PathValue("action")
	if assetID == "cancel" {
		s.handleWorkbenchCancelRequest(w, r, action)
		return
	}
	switch action {
	case "catalog":
		s.handleWorkbenchCatalog(w, r)
	case "table-detail":
		s.handleWorkbenchTableDetail(w, r)
	case "table-ddl-preview":
		s.handleWorkbenchTableDDLPreview(w, r)
	case "object-source":
		s.handleWorkbenchObjectSource(w, r)
	case "table-data":
		s.handleWorkbenchTableData(w, r)
	case "explain":
		s.handleWorkbenchExplain(w, r)
	case "format-sql":
		s.handleWorkbenchFormatSQL(w, r)
	case "diagnose-sql":
		s.handleWorkbenchDiagnoseSQL(w, r)
	case "query":
		s.handleWorkbenchQuery(w, r)
	case "policy-check":
		s.handleWorkbenchPolicyCheck(w, r)
	default:
		writeError(w, http.StatusNotFound, "not_found", "未知的工作台操作")
	}
}

func (s *Server) handleWorkbenchCancel(w http.ResponseWriter, r *http.Request) {
	s.handleWorkbenchCancelRequest(w, r, r.PathValue("requestId"))
}

func (s *Server) handleWorkbenchCancelRequest(w http.ResponseWriter, r *http.Request, requestID string) {
	reqID := strings.TrimSpace(requestID)
	if reqID == "" {
		writeError(w, http.StatusBadRequest, "missing_request_id", "requestId 不能为空")
		return
	}
	ok, err := s.worker.Cancel(r.Context(), reqID)
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_cancel_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"cancelled": ok})
}

func (s *Server) handleWorkbenchHistory(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	limit, offset := parseLimitOffset(r, 50)
	filter := db.AuditFilter{
		AssetID: asset.ID,
		OpKind:  "query",
		Limit:   limit,
		Offset:  offset,
	}
	if !p.IsSuperAdmin {
		filter.UserID = p.User.ID
	}
	items, err := s.audit.Search(r.Context(), filter)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	if items == nil {
		items = []db.AuditLog{}
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleWorkbenchQuery(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		RequestID string `json:"requestId"`
		Database  string `json:"database"`
		SQL       string `json:"sql"`
		MaxRows   int    `json:"maxRows"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.SQL) == "" {
		writeError(w, http.StatusBadRequest, "empty_sql", "SQL 语句不能为空")
		return
	}
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), req.Database, "")
	if !ok {
		return
	}
	envPol, _ := s.store.GetEnvPolicy(r.Context(), asset.EnvTier)

	isWrite := isWriteStatement(req.SQL)
	if isWrite {
		if asset.ReadOnly || envPol.RequireTicket {
			writeError(w, http.StatusForbidden, "ticket_required", "当前环境或数据源配置要求写操作通过审批工单执行")
			return
		}
		if !p.HasCapability("query:write_direct") {
			writeError(w, http.StatusForbidden, "write_forbidden", "当前角色无权直接执行写语句，请提交变更工单")
			return
		}
		if !envPol.AllowDirectDDL && isDDLStatement(req.SQL) {
			writeError(w, http.StatusForbidden, "ddl_forbidden", "当前环境禁止直接执行 DDL，请提交变更工单")
			return
		}
	}

	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	if isWrite {
		prof.ReadOnly = false
	} else {
		prof.ReadOnly = true
	}

	maxRows := req.MaxRows
	if maxRows <= 0 || maxRows > 5000 {
		maxRows = 1000
	}
	reqID := firstString(strings.TrimSpace(req.RequestID), db.NewUUIDv7())
	qRes, err := s.worker.Query(r.Context(), worker.QueryParams{
		RequestID:    reqID,
		TenantUserID: p.User.ID,
		Profile:      prof,
		Database:     firstString(req.Database, asset.DBName),
		SQL:          req.SQL,
		TicketExec:   false,
		Limits:       worker.QueryLimits{MaxRows: maxRows, MaxBytes: 4 * 1024 * 1024, MaxCellBytes: 65536},
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_query_failed", err.Error())
		return
	}

	// Layer 4 dynamic PII masking across primary result and multi-statement resultSets.
	maskedRows, maskCount := rbac.MaskQueryRows(qRes.Columns, qRes.Rows, p.MaskingRules)
	qRes.Rows = maskedRows
	for i := range qRes.ResultSets {
		rsMasked, rsCount := rbac.MaskQueryRows(qRes.ResultSets[i].Columns, qRes.ResultSets[i].Rows, p.MaskingRules)
		qRes.ResultSets[i].Rows = rsMasked
		maskCount += rsCount
	}

	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, asset.ID, asset.EnvTier, "query", "workbench_query", riskForSQL(isWrite, asset.EnvTier), clientIP(r), map[string]any{
		"database":  firstString(req.Database, asset.DBName),
		"sql":       truncateStr(req.SQL, 2000),
		"elapsedMs": qRes.ElapsedMs,
		"maskCount": maskCount,
	})

	writeJSON(w, http.StatusOK, map[string]any{
		"requestId": reqID,
		"result":    qRes,
		"maskCount": maskCount,
		"envPolicy": envPol,
	})
}

func (s *Server) handleWorkbenchPolicyCheck(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Database string `json:"database"`
		SQL      string `json:"sql"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), req.Database, "")
	if !ok {
		return
	}
	var ruleSet json.RawMessage
	if envPol, err := s.store.GetEnvPolicy(r.Context(), asset.EnvTier); err == nil {
		var parsed struct {
			SQLRuleSet json.RawMessage `json:"sqlRuleSet"`
		}
		if json.Unmarshal(envPol.PolicyJSON, &parsed) == nil && len(parsed.SQLRuleSet) > 0 {
			ruleSet = parsed.SQLRuleSet
		}
	}

	polRes, err := s.worker.PolicyCheck(r.Context(), worker.PolicyCheckParams{
		Driver:      asset.DriverKey,
		Environment: asset.EnvTier,
		SQL:         req.SQL,
		RuleSet:     ruleSet,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "policy_check_failed", err.Error())
		return
	}
	rbRes, _ := s.worker.RollbackPlan(r.Context(), worker.RollbackPlanParams{
		Driver: asset.DriverKey,
		Schema: firstString(req.Database, asset.DBName),
		SQL:    req.SQL,
	})
	writeJSON(w, http.StatusOK, map[string]any{
		"policy":       polRes,
		"rollbackPlan": rbRes,
	})
}

func isWriteStatement(sqlText string) bool {
	trimmed := strings.TrimSpace(sqlText)
	up := strings.ToUpper(trimmed)
	for _, prefix := range []string{"SELECT ", "WITH ", "SHOW ", "DESCRIBE ", "DESC ", "EXPLAIN "} {
		if strings.HasPrefix(up, prefix) {
			return false
		}
	}
	return true
}

func isDDLStatement(sqlText string) bool {
	up := strings.ToUpper(sqlText)
	for _, kw := range []string{"CREATE ", "ALTER ", "DROP ", "TRUNCATE ", "RENAME "} {
		if strings.Contains(up, kw) {
			return true
		}
	}
	return false
}

func riskForSQL(isWrite bool, envTier string) string {
	if isWrite && envTier == "prod" {
		return "high"
	}
	if isWrite {
		return "medium"
	}
	return "low"
}

func truncateStr(s string, max int) string {
	if len(s) <= max {
		return s
	}
	return s[:max]
}
