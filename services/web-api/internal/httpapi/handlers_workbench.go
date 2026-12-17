package httpapi

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"regexp"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func enrichWorkerError(asset db.Asset, err error) string {
	if err == nil {
		return ""
	}
	msg := err.Error()
	lower := strings.ToLower(msg)
	isAuthErr := strings.Contains(msg, "-2501") ||
		strings.Contains(msg, "无效的用户名或密码") ||
		strings.Contains(msg, "ORA-01017") ||
		strings.Contains(lower, "access denied for user") ||
		strings.Contains(lower, "password authentication failed") ||
		strings.Contains(lower, "login failed for user") ||
		strings.Contains(lower, "invalid username/password") ||
		strings.Contains(lower, "authentication failed")

	if !asset.HasSecret && !isLocalFileAsset(asset) && isAuthErr {
		return fmt.Sprintf("该连接尚未保存数据库密码（可能由桌面端导入或未填写密码），请在「资产管理 → 编辑连接」中填写密码后重试。原始错误: %s", msg)
	}
	if strings.Contains(msg, "-2501") || strings.Contains(msg, "无效的用户名或密码") {
		return fmt.Sprintf("达梦数据库认证失败（DMException -2501：用户名或密码错误），请检查连接用户名/密码是否正确，或确认账户状态。原始错误: %s", msg)
	}
	if strings.Contains(msg, "-2502") {
		return fmt.Sprintf("达梦数据库账户已被锁定或状态异常（DMException -2502），请使用管理员账户解锁后再试。原始错误: %s", msg)
	}
	if strings.Contains(msg, "ORA-01017") {
		return fmt.Sprintf("Oracle 用户名或密码无效（ORA-01017），请核对凭据与目标服务名。原始错误: %s", msg)
	}
	if strings.Contains(lower, "access denied for user") ||
		strings.Contains(lower, "password authentication failed") ||
		strings.Contains(lower, "login failed for user") {
		return fmt.Sprintf("数据库用户名或密码验证失败，请核对连接凭据及白名单权限。原始错误: %s", msg)
	}
	return msg
}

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
	forceRefresh := r.URL.Query().Get("forceRefresh") == "true" || r.URL.Query().Get("refresh") == "true"
	schemaRes, err := s.worker.Schema(r.Context(), worker.SchemaParams{
		RequestID:    db.NewUUIDv7(),
		TenantUserID: p.User.ID,
		Profile:      prof,
		Database:     firstString(database, asset.DBName),
		ForceRefresh: forceRefresh,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_schema_failed", enrichWorkerError(asset, err))
		return
	}
	// Filter databases, schemas, and tables against fine-grained RBAC grants.
	if !rbac.CanManageAllAssets(p) {
		targetDB := firstString(database, asset.DBName)
		if len(schemaRes.Databases) > 0 {
			filteredDBs := make([]string, 0, len(schemaRes.Databases))
			for _, dbItem := range schemaRes.Databases {
				if okDB, _ := s.rbac.CanAccessAssetScope(r.Context(), p, asset, dbItem, "", ""); okDB {
					filteredDBs = append(filteredDBs, dbItem)
				}
			}
			schemaRes.Databases = filteredDBs
		}
		if len(schemaRes.Schemas) > 0 {
			filteredSchemas := make([]string, 0, len(schemaRes.Schemas))
			for _, schItem := range schemaRes.Schemas {
				if okSch, _ := s.rbac.CanAccessAssetScope(r.Context(), p, asset, targetDB, schItem, ""); okSch {
					filteredSchemas = append(filteredSchemas, schItem)
				}
			}
			schemaRes.Schemas = filteredSchemas
		}
		if len(schemaRes.Tables) > 0 {
			filtered := make([]worker.SchemaTable, 0, len(schemaRes.Tables))
			for _, tbl := range schemaRes.Tables {
				okTbl, _ := s.rbac.CanAccessAssetScope(r.Context(), p, asset, targetDB, tbl.Schema, tbl.Name)
				if okTbl {
					filtered = append(filtered, tbl)
				}
			}
			schemaRes.Tables = filtered
		}
	}
	writeJSON(w, http.StatusOK, schemaRes)
}

func (s *Server) handleWorkbenchCatalog(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		RequestID    string              `json:"requestId"`
		Database     string              `json:"database"`
		Node         *worker.CatalogNode `json:"node"`
		ForceRefresh bool                `json:"forceRefresh"`
	}
	if err := decodeJSON(r, &req); err != nil && !errors.Is(err, io.EOF) {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	isRootConnection := req.Node == nil || req.Node.Kind == "" || req.Node.Kind == "connection"
	dbName := req.Database
	schemaName := ""
	if req.Node != nil {
		if dbName == "" {
			dbName = req.Node.Database
		}
		if dbName == "" && req.Node.Kind == "database" {
			dbName = req.Node.Name
		}
		schemaName = req.Node.Schema
		if schemaName == "" && req.Node.Kind == "schema" {
			schemaName = req.Node.Name
		}
	}
	authDB, authSchema := dbName, schemaName
	if isRootConnection {
		// Expanding a connection lists top-level databases/schemas, which are filtered
		// per-node below. Do not block users whose grant is for a non-default database
		// (e.g., MongoDB default "admin" vs granted "appdb").
		authDB = ""
		authSchema = ""
	}
	asset, ok := s.loadAuthorizedAssetScope(w, r, r.PathValue("assetId"), authDB, authSchema, "")
	if !ok {
		return
	}
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	if dbName != "" && !isRootConnection {
		prof.Database = dbName
	}
	reqID := firstString(strings.TrimSpace(req.RequestID), db.NewUUIDv7())
	catRes, err := s.worker.Catalog(r.Context(), worker.CatalogParams{
		RequestID:    reqID,
		TenantUserID: p.User.ID,
		Profile:      prof,
		Node:         req.Node,
		ForceRefresh: req.ForceRefresh,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_catalog_failed", enrichWorkerError(asset, err))
		return
	}
	if !rbac.CanManageAllAssets(p) && len(catRes.Nodes) > 0 {
		filtered := make([]worker.CatalogNode, 0, len(catRes.Nodes))
		for _, node := range catRes.Nodes {
			nodeDB := firstString(node.Database, firstString(dbName, asset.DBName))
			switch node.Kind {
			case "database":
				dbCandidate := firstString(node.Database, node.Name)
				if allowed, _ := s.rbac.CanAccessAssetScope(r.Context(), p, asset, dbCandidate, "", ""); !allowed {
					continue
				}
			case "schema":
				schCandidate := firstString(node.Schema, node.Name)
				if allowed, _ := s.rbac.CanAccessAssetScope(r.Context(), p, asset, nodeDB, schCandidate, ""); !allowed {
					continue
				}
			case "serverAccounts", "user", "tablespaces":
				continue
			case "table", "view", "materializedView", "materialized_view", "mongoCollection", "function", "procedure", "package", "trigger", "sequence", "event":
				nodeObj := firstString(node.Object, node.Name)
				nodeSch := firstString(node.Schema, schemaName)
				if allowed, _ := s.rbac.CanAccessAssetScope(r.Context(), p, asset, nodeDB, nodeSch, nodeObj); !allowed {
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
	asset, ok := s.loadAuthorizedAssetScope(w, r, r.PathValue("assetId"), req.Database, req.Schema, req.Table)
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
		writeError(w, http.StatusBadGateway, "worker_table_detail_failed", enrichWorkerError(asset, err))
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
		writeError(w, http.StatusBadGateway, "worker_ddl_preview_failed", enrichWorkerError(asset, err))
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
	asset, ok := s.loadAuthorizedAssetScope(w, r, r.PathValue("assetId"), dbName, req.Node.Schema, tableCheck)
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
		writeError(w, http.StatusBadGateway, "worker_object_source_failed", enrichWorkerError(asset, err))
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
	asset, ok := s.loadAuthorizedAssetScope(w, r, r.PathValue("assetId"), req.Database, req.Schema, req.Table)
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
		writeError(w, http.StatusBadGateway, "worker_table_data_failed", enrichWorkerError(asset, err))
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
	asset, ok := s.loadAuthorizedAssetScope(w, r, r.PathValue("assetId"), req.Database, req.Schema, req.Table)
	if !ok {
		return
	}
	envPol, _ := s.store.GetEnvPolicy(r.Context(), asset.EnvTier)
	if !req.PreviewOnly {
		if asset.ReadOnly || envPol.RequireTicket {
			writeError(w, http.StatusForbidden, "ticket_required", "当前环境或数据源配置要求写操作通过审批工单执行")
			return
		}
		canWriteScope, _ := s.rbac.CanWriteAssetScope(r.Context(), p, asset, firstString(req.Database, asset.DBName), req.Schema)
		if !canWriteScope {
			writeError(w, http.StatusForbidden, "grant_read_only", "当前数据库或 Schema 仅授予只读权限，禁止直接修改数据")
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
		writeError(w, http.StatusBadGateway, "worker_data_commit_failed", enrichWorkerError(asset, err))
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
	asset, ok := s.loadAuthorizedAssetScope(w, r, r.PathValue("assetId"), req.Database, req.Schema, "")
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
		writeError(w, http.StatusBadGateway, "worker_explain_failed", enrichWorkerError(asset, err))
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

func (s *Server) triggerAsyncMetadataWarm(userID string, asset db.Asset, database, schema string) {
	if asset.AssetKind != "database" {
		return
	}
	drv := strings.ToLower(asset.DriverKey)
	for _, skip := range []string{"redis", "elastic", "opensearch", "nacos", "consul", "kafka", "mongo", "influx", "mqtt"} {
		if strings.Contains(drv, skip) {
			return
		}
	}
	targetDB := firstString(strings.TrimSpace(database), asset.DBName)
	key := strings.TrimSpace(userID) + "|" + asset.ID + "|" + targetDB + "|" + strings.TrimSpace(schema)
	now := time.Now()

	s.warmMu.Lock()
	if s.warmInFlight == nil {
		s.warmInFlight = make(map[string]time.Time)
	}
	if prev, ok := s.warmInFlight[key]; ok && now.Sub(prev) < 30*time.Second {
		s.warmMu.Unlock()
		return
	}
	s.warmInFlight[key] = now
	s.warmMu.Unlock()

	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		return
	}
	prof.ReadOnly = true
	if targetDB != "" {
		prof.Database = targetDB
	}

	go func() {
		ctx, cancel := context.WithTimeout(context.Background(), 15*time.Second)
		defer cancel()
		_, _ = s.worker.WarmMetadata(ctx, worker.WarmMetadataParams{
			TenantUserID: userID,
			Profile:      prof,
			Database:     targetDB,
			Schema:       strings.TrimSpace(schema),
		})
	}()
}

func (s *Server) clearWarmThrottle(assetID string) {
	needle := "|" + assetID + "|"
	s.warmMu.Lock()
	for k := range s.warmInFlight {
		if strings.Contains(k, needle) {
			delete(s.warmInFlight, k)
		}
	}
	s.warmMu.Unlock()
}

func (s *Server) handleWorkbenchDiagnoseSQL(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		Database string `json:"database"`
		Schema   string `json:"schema"`
		SQL      string `json:"sql"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	asset, ok := s.loadAuthorizedAssetScope(w, r, r.PathValue("assetId"), req.Database, req.Schema, "")
	if !ok {
		return
	}
	targetDB := firstString(req.Database, asset.DBName)
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	prof.ReadOnly = true
	if targetDB != "" {
		prof.Database = targetDB
	}
	res, err := s.worker.DiagnoseSQL(r.Context(), worker.DiagnoseSQLParams{
		Driver:       asset.DriverKey,
		Database:     targetDB,
		Schema:       req.Schema,
		SQL:          req.SQL,
		TenantUserID: p.User.ID,
		ConnectionID: asset.ID,
		Profile:      &prof,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_diagnose_sql_failed", err.Error())
		return
	}
	if !res.MetadataFresh {
		s.triggerAsyncMetadataWarm(p.User.ID, asset, targetDB, req.Schema)
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchCompleteSQL(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		Database  string `json:"database"`
		Schema    string `json:"schema"`
		SQL       string `json:"sql"`
		Cursor    int    `json:"cursor"`
		MaxItems  int    `json:"maxItems"`
		Automatic bool   `json:"automatic"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	asset, ok := s.loadAuthorizedAssetScope(w, r, r.PathValue("assetId"), req.Database, req.Schema, "")
	if !ok {
		return
	}
	targetDB := firstString(req.Database, asset.DBName)
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	prof.ReadOnly = true
	if targetDB != "" {
		prof.Database = targetDB
	}
	res, err := s.worker.CompleteSQL(r.Context(), worker.CompleteSQLParams{
		Driver:       asset.DriverKey,
		Database:     targetDB,
		Schema:       req.Schema,
		SQL:          req.SQL,
		Cursor:       req.Cursor,
		MaxItems:     req.MaxItems,
		Automatic:    req.Automatic,
		TenantUserID: p.User.ID,
		ConnectionID: asset.ID,
		Profile:      &prof,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_complete_sql_failed", err.Error())
		return
	}
	if !rbac.CanManageAllAssets(p) && len(res.Items) > 0 {
		filtered := make([]worker.CompletionItem, 0, len(res.Items))
		for _, item := range res.Items {
			if item.Kind == "table" || item.Kind == "view" || item.Kind == "materializedView" {
				objName := item.Label
				objSchema := req.Schema
				if idx := strings.LastIndex(objName, "."); idx >= 0 && idx+1 < len(objName) {
					objSchema = firstString(objName[:idx], objSchema)
					objName = objName[idx+1:]
				}
				allowed, _ := s.rbac.CanAccessAssetScope(r.Context(), p, asset, targetDB, objSchema, objName)
				if !allowed {
					continue
				}
			}
			filtered = append(filtered, item)
		}
		res.Items = filtered
	}
	if !res.MetadataFresh {
		s.triggerAsyncMetadataWarm(p.User.ID, asset, targetDB, req.Schema)
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchWarmMetadata(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		Database     string `json:"database"`
		Schema       string `json:"schema"`
		ForceRefresh bool   `json:"forceRefresh"`
	}
	if err := decodeJSON(r, &req); err != nil && !errors.Is(err, io.EOF) {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	asset, ok := s.loadAuthorizedAssetScope(w, r, r.PathValue("assetId"), req.Database, req.Schema, "")
	if !ok {
		return
	}
	targetDB := firstString(req.Database, asset.DBName)
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	prof.ReadOnly = true
	if targetDB != "" {
		prof.Database = targetDB
	}
	if req.ForceRefresh {
		s.clearWarmThrottle(asset.ID)
	}
	res, err := s.worker.WarmMetadata(r.Context(), worker.WarmMetadataParams{
		TenantUserID: p.User.ID,
		Profile:      prof,
		Database:     targetDB,
		Schema:       strings.TrimSpace(req.Schema),
		ForceRefresh: req.ForceRefresh,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_warm_metadata_failed", err.Error())
		return
	}
	if !rbac.CanManageAllAssets(p) && len(res.Tables) > 0 {
		filtered := make(map[string][]string, len(res.Tables))
		for k, cols := range res.Tables {
			objName := k
			objSchema := req.Schema
			if idx := strings.LastIndex(objName, "."); idx >= 0 && idx+1 < len(objName) {
				objSchema = firstString(objName[:idx], objSchema)
				objName = objName[idx+1:]
			}
			allowed, _ := s.rbac.CanAccessAssetScope(r.Context(), p, asset, targetDB, objSchema, objName)
			if allowed {
				filtered[k] = cols
			}
		}
		res.Tables = filtered
	}
	key := strings.TrimSpace(p.User.ID) + "|" + asset.ID + "|" + targetDB + "|" + strings.TrimSpace(req.Schema)
	s.warmMu.Lock()
	if s.warmInFlight == nil {
		s.warmInFlight = make(map[string]time.Time)
	}
	s.warmInFlight[key] = time.Now()
	s.warmMu.Unlock()
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchInvalidateMetadata(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		Database string `json:"database"`
	}
	if err := decodeJSON(r, &req); err != nil && !errors.Is(err, io.EOF) {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), req.Database, "")
	if !ok {
		return
	}
	targetDB := firstString(req.Database, asset.DBName)
	s.clearWarmThrottle(asset.ID)
	res, err := s.worker.InvalidateMetadata(r.Context(), worker.InvalidateMetadataParams{
		TenantUserID: p.User.ID,
		ConnectionID: asset.ID,
		Database:     targetDB,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_invalidate_metadata_failed", err.Error())
		return
	}
	if s.events != nil {
		s.events.Broadcast("metadata.invalidated", map[string]any{
			"assetId":  asset.ID,
			"database": targetDB,
		})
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
	case "complete-sql":
		s.handleWorkbenchCompleteSQL(w, r)
	case "warm-metadata":
		s.handleWorkbenchWarmMetadata(w, r)
	case "invalidate-metadata":
		s.handleWorkbenchInvalidateMetadata(w, r)
	case "symbol-info":
		s.handleWorkbenchSymbolInfo(w, r)
	case "optimize-sql":
		s.handleWorkbenchOptimizeSQL(w, r)
	case "convert-sql":
		s.handleWorkbenchConvertSQL(w, r)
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

var (
	sqlUseDBRe        = regexp.MustCompile(`(?i)\bUSE\s+[` + "`\"" + `]?([a-zA-Z0-9_$-]+)[` + "`\"" + `]?\b`)
	sqlQualifiedRefRe = regexp.MustCompile(`(?i)\b(?:FROM|JOIN|INTO|UPDATE|TABLE|TRUNCATE)\s+[` + "`\"" + `]?([a-zA-Z0-9_$-]+)[` + "`\"" + `]?\s*\.\s*[` + "`\"" + `]?[a-zA-Z0-9_$-]+[` + "`\"" + `]?`)
)

func (s *Server) checkSQLGrantBoundaries(ctx context.Context, p *rbac.Principal, asset db.Asset, targetDB, sqlText string) string {
	if p == nil || rbac.CanManageAllAssets(p) {
		return ""
	}
	for _, m := range sqlUseDBRe.FindAllStringSubmatch(sqlText, -1) {
		if len(m) >= 2 && m[1] != "" {
			if ok, _ := s.rbac.CanAccessAssetScope(ctx, p, asset, m[1], "", ""); !ok {
				return fmt.Sprintf("无权切换到未授权数据库 %s", m[1])
			}
		}
	}
	restricted, allowedSchemas, err := s.rbac.RestrictedSchemasForDB(ctx, p, asset, targetDB)
	if err != nil || !restricted {
		return ""
	}
	allowedSet := make(map[string]struct{}, len(allowedSchemas))
	for _, sch := range allowedSchemas {
		allowedSet[strings.ToLower(sch)] = struct{}{}
	}
	for _, m := range sqlQualifiedRefRe.FindAllStringSubmatch(sqlText, -1) {
		if len(m) < 2 {
			continue
		}
		sch := strings.ToLower(strings.TrimSpace(m[1]))
		if sch == "" {
			continue
		}
		if _, ok := allowedSet[sch]; !ok {
			return fmt.Sprintf("无权访问未授权的 Schema: %s", m[1])
		}
	}
	return ""
}

func (s *Server) handleWorkbenchQuery(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		RequestID string `json:"requestId"`
		Database  string `json:"database"`
		Schema    string `json:"schema"`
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
	asset, ok := s.loadAuthorizedAssetScope(w, r, r.PathValue("assetId"), req.Database, req.Schema, "")
	if !ok {
		return
	}
	targetDB := firstString(req.Database, asset.DBName)
	isMongo := isMongoDriver(asset.DriverKey)
	if !isMongo {
		if errMsg := s.checkSQLGrantBoundaries(r.Context(), p, asset, targetDB, req.SQL); errMsg != "" {
			writeError(w, http.StatusForbidden, "asset_forbidden", errMsg)
			return
		}
	}
	envPol, _ := s.store.GetEnvPolicy(r.Context(), asset.EnvTier)

	var (
		mongoCmd string
		isWrite  bool
		isDDL    bool
	)
	if isMongo {
		mongoCmd, isWrite, isDDL = classifyMongoCommand(req.SQL)
	} else {
		isWrite = isWriteStatement(req.SQL)
		isDDL = isDDLStatement(req.SQL)
	}
	if isWrite {
		if asset.ReadOnly || envPol.RequireTicket {
			writeError(w, http.StatusForbidden, "ticket_required", "当前生产环境或只读数据源禁止直接写入，请提交变更工单审批执行")
			return
		}
		canWriteScope, _ := s.rbac.CanWriteAssetScope(r.Context(), p, asset, targetDB, req.Schema)
		if !canWriteScope {
			writeError(w, http.StatusForbidden, "grant_read_only", "当前数据库或 Schema 仅授予只读权限，禁止直接写入")
			return
		}
		if !p.HasCapability("query:write_direct") {
			writeError(w, http.StatusForbidden, "write_forbidden", "当前角色无权直接执行写语句，请提交变更工单")
			return
		}
		if !isMongo && !envPol.AllowDirectDDL && isDDL {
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
		writeError(w, http.StatusBadGateway, "worker_query_failed", enrichWorkerError(asset, err))
		return
	}
	if isWrite && isDDL {
		s.clearWarmThrottle(asset.ID)
	}

	// Layer 4 dynamic PII masking across primary result and multi-statement resultSets.
	maskedRows, maskCount := rbac.MaskQueryRows(qRes.Columns, qRes.Rows, p.MaskingRules)
	qRes.Rows = maskedRows
	for i := range qRes.ResultSets {
		rsMasked, rsCount := rbac.MaskQueryRows(qRes.ResultSets[i].Columns, qRes.ResultSets[i].Rows, p.MaskingRules)
		qRes.ResultSets[i].Rows = rsMasked
		maskCount += rsCount
	}

	if isMongo {
		_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, asset.ID, asset.EnvTier, "mongodb", "mongo_"+firstString(mongoCmd, "command"), riskForSQL(isWrite || isDDL, asset.EnvTier), clientIP(r), map[string]any{
			"database":    targetDB,
			"commandName": mongoCmd,
			"isWrite":     isWrite,
			"isDDL":       isDDL,
			"payload":     truncateStr(req.SQL, 2000),
			"elapsedMs":   qRes.ElapsedMs,
			"maskCount":   maskCount,
		})
	} else {
		_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, asset.ID, asset.EnvTier, "query", "workbench_query", riskForSQL(isWrite, asset.EnvTier), clientIP(r), map[string]any{
			"database":  targetDB,
			"sql":       truncateStr(req.SQL, 2000),
			"elapsedMs": qRes.ElapsedMs,
			"maskCount": maskCount,
		})
	}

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

func isMongoDriver(driverKey string) bool {
	d := strings.ToLower(strings.TrimSpace(driverKey))
	return strings.Contains(d, "mongo") || strings.Contains(d, "documentdb")
}

func classifyMongoCommand(raw string) (cmdName string, isWrite bool, isDDL bool) {
	trimmed := strings.TrimSpace(raw)
	if trimmed == "" {
		return "", false, false
	}
	dec := json.NewDecoder(strings.NewReader(trimmed))
	tok, err := dec.Token()
	if err != nil {
		return "", true, false
	}
	if delim, ok := tok.(json.Delim); !ok || delim != '{' {
		return "", true, false
	}
	keyTok, err := dec.Token()
	if err != nil {
		return "", true, false
	}
	keyStr, ok := keyTok.(string)
	if !ok {
		return "", true, false
	}
	cmdName = strings.ToLower(strings.TrimSpace(keyStr))
	switch cmdName {
	case "find", "count", "distinct", "listcollections", "listdatabases", "listindexes",
		"collstats", "dbstats", "ping", "hello", "ismaster", "buildinfo", "serverstatus",
		"explain", "validate", "datasize", "connectionstatus", "usersinfo", "rolesinfo":
		return cmdName, false, false
	case "aggregate":
		var payload struct {
			Pipeline []map[string]any `json:"pipeline"`
		}
		if err := json.Unmarshal([]byte(trimmed), &payload); err != nil {
			return cmdName, true, false
		}
		for _, stage := range payload.Pipeline {
			if _, ok := stage["$out"]; ok {
				return cmdName, true, false
			}
			if _, ok := stage["$merge"]; ok {
				return cmdName, true, false
			}
		}
		return cmdName, false, false
	case "create", "drop", "dropdatabase", "renamecollection", "createindexes", "dropindexes", "collmod":
		return cmdName, true, true
	default:
		return cmdName, true, false
	}
}

func stripLeadingSQLComments(sqlText string) string {
	s := strings.TrimSpace(sqlText)
	for len(s) > 0 {
		if strings.HasPrefix(s, "--") {
			if nl := strings.IndexByte(s, '\n'); nl >= 0 {
				s = strings.TrimSpace(s[nl+1:])
				continue
			}
			return ""
		}
		if strings.HasPrefix(s, "/*") {
			if end := strings.Index(s[2:], "*/"); end >= 0 {
				s = strings.TrimSpace(s[2+end+2:])
				continue
			}
			return ""
		}
		break
	}
	return s
}

func isWriteStatement(sqlText string) bool {
	trimmed := stripLeadingSQLComments(sqlText)
	if trimmed == "" {
		return false
	}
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
