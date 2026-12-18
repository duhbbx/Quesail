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

func (s *Server) handleWorkbenchStatementTemplate(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		RequestID string `json:"requestId"`
		Database  string `json:"database"`
		Schema    string `json:"schema"`
		Table     string `json:"table"`
		Kind      string `json:"kind"`
		Key       string `json:"key"`
		Template  string `json:"template"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	req.Table = strings.TrimSpace(req.Table)
	if req.Table == "" {
		writeError(w, http.StatusBadRequest, "missing_table", "表名不能为空")
		return
	}
	tpl := strings.ToLower(strings.TrimSpace(req.Template))
	switch tpl {
	case "select", "count", "insert", "update", "delete":
	default:
		writeError(w, http.StatusBadRequest, "invalid_template", "不支持的 SQL 模板类型")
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
	res, err := s.worker.StatementTemplate(r.Context(), worker.StatementTemplateParams{
		RequestID:    firstString(strings.TrimSpace(req.RequestID), db.NewUUIDv7()),
		TenantUserID: p.User.ID,
		Profile:      prof,
		Database:     firstString(req.Database, asset.DBName),
		Schema:       req.Schema,
		Table:        req.Table,
		Kind:         req.Kind,
		Key:          req.Key,
		Template:     tpl,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_statement_template_failed", enrichWorkerError(asset, err))
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchTableActionSQL(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		RequestID  string `json:"requestId"`
		Database   string `json:"database"`
		Schema     string `json:"schema"`
		Table      string `json:"table"`
		Kind       string `json:"kind"`
		Key        string `json:"key"`
		Action     string `json:"action"`
		TargetName string `json:"targetName"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	req.Table = strings.TrimSpace(req.Table)
	if req.Table == "" {
		writeError(w, http.StatusBadRequest, "missing_table", "对象名不能为空")
		return
	}
	act := strings.ToLower(strings.TrimSpace(req.Action))
	switch act {
	case "rename", "copy_structure", "copy_data", "truncate", "drop", "drop_cascade", "refresh_mv", "call":
	default:
		writeError(w, http.StatusBadRequest, "invalid_action", "不支持的对象 SQL 操作类型")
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
	res, err := s.worker.TableActionSQL(r.Context(), worker.TableActionSQLParams{
		RequestID:    firstString(strings.TrimSpace(req.RequestID), db.NewUUIDv7()),
		TenantUserID: p.User.ID,
		Profile:      prof,
		Database:     firstString(req.Database, asset.DBName),
		Schema:       req.Schema,
		Table:        req.Table,
		Kind:         req.Kind,
		Key:          req.Key,
		Action:       act,
		TargetName:   strings.TrimSpace(req.TargetName),
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_table_action_sql_failed", enrichWorkerError(asset, err))
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchExportResult(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		RequestID   string                     `json:"requestId"`
		Database    string                     `json:"database"`
		Schema      string                     `json:"schema"`
		TableName   string                     `json:"tableName"`
		Format      string                     `json:"format"`
		Columns     []string                   `json:"columns"`
		ColumnTypes []string                   `json:"columnTypes"`
		Rows        [][]any                    `json:"rows"`
		Options     worker.ExportResultOptions `json:"options"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if len(req.Columns) == 0 {
		writeError(w, http.StatusBadRequest, "missing_columns", "导出列不能为空")
		return
	}
	fmtKey := strings.ToLower(strings.TrimSpace(req.Format))
	switch fmtKey {
	case "sql", "csv", "json", "markdown", "html", "ndjson", "xlsx":
	default:
		writeError(w, http.StatusBadRequest, "invalid_format", "不支持的导出格式")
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
	res, err := s.worker.ExportResult(r.Context(), worker.ExportResultParams{
		RequestID:    firstString(strings.TrimSpace(req.RequestID), db.NewUUIDv7()),
		TenantUserID: p.User.ID,
		Profile:      prof,
		Database:     firstString(req.Database, asset.DBName),
		Schema:       strings.TrimSpace(req.Schema),
		TableName:    strings.TrimSpace(req.TableName),
		Format:       fmtKey,
		Columns:      req.Columns,
		ColumnTypes:  req.ColumnTypes,
		Rows:         req.Rows,
		Options:      req.Options,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_export_result_failed", enrichWorkerError(asset, err))
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchSchemaCompare(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		RequestID      string                      `json:"requestId"`
		SourceAssetID  string                      `json:"sourceAssetId"`
		TargetAssetID  string                      `json:"targetAssetId"`
		SourceDatabase string                      `json:"sourceDatabase"`
		TargetDatabase string                      `json:"targetDatabase"`
		SourceSchema   string                      `json:"sourceSchema"`
		TargetSchema   string                      `json:"targetSchema"`
		Options        worker.SchemaCompareOptions `json:"options"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	srcAsset, ok := s.loadAuthorizedAssetScope(w, r, req.SourceAssetID, req.SourceDatabase, req.SourceSchema, "")
	if !ok {
		return
	}
	tgtAsset, ok := s.loadAuthorizedAssetScope(w, r, req.TargetAssetID, req.TargetDatabase, req.TargetSchema, "")
	if !ok {
		return
	}
	srcProf, err := s.inspection.BuildWorkerProfile(srcAsset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	tgtProf, err := s.inspection.BuildWorkerProfile(tgtAsset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	srcProf.ReadOnly = true
	tgtProf.ReadOnly = true

	opts := req.Options
	if !opts.IncludeTables && !opts.IncludeViews {
		opts.IncludeTables = true
		opts.IncludeViews = true
		opts.IgnoreTableOptions = true
		opts.IgnoreAutoIncrement = true
		opts.CaseInsensitiveNames = true
		opts.DetectRenames = true
	}

	res, err := s.worker.SchemaCompare(r.Context(), worker.SchemaCompareParams{
		RequestID:      firstString(strings.TrimSpace(req.RequestID), db.NewUUIDv7()),
		TenantUserID:   p.User.ID,
		SourceProfile:  srcProf,
		TargetProfile:  tgtProf,
		SourceDatabase: firstString(req.SourceDatabase, srcAsset.DBName),
		TargetDatabase: firstString(req.TargetDatabase, tgtAsset.DBName),
		SourceSchema:   strings.TrimSpace(req.SourceSchema),
		TargetSchema:   strings.TrimSpace(req.TargetSchema),
		Options:        opts,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_schema_compare_failed", enrichWorkerError(tgtAsset, err))
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchDataCompare(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		RequestID      string                    `json:"requestId"`
		SourceAssetID  string                    `json:"sourceAssetId"`
		TargetAssetID  string                    `json:"targetAssetId"`
		SourceDatabase string                    `json:"sourceDatabase"`
		TargetDatabase string                    `json:"targetDatabase"`
		SourceSchema   string                    `json:"sourceSchema"`
		TargetSchema   string                    `json:"targetSchema"`
		SourceTable    string                    `json:"sourceTable"`
		TargetTable    string                    `json:"targetTable"`
		Options        worker.DataCompareOptions `json:"options"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	req.SourceTable = strings.TrimSpace(req.SourceTable)
	req.TargetTable = strings.TrimSpace(req.TargetTable)
	if req.SourceTable == "" || req.TargetTable == "" {
		writeError(w, http.StatusBadRequest, "missing_table", "源表和目标表均不能为空")
		return
	}
	srcAsset, ok := s.loadAuthorizedAssetScope(w, r, req.SourceAssetID, req.SourceDatabase, req.SourceSchema, req.SourceTable)
	if !ok {
		return
	}
	tgtAsset, ok := s.loadAuthorizedAssetScope(w, r, req.TargetAssetID, req.TargetDatabase, req.TargetSchema, req.TargetTable)
	if !ok {
		return
	}
	srcProf, err := s.inspection.BuildWorkerProfile(srcAsset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	tgtProf, err := s.inspection.BuildWorkerProfile(tgtAsset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	srcProf.ReadOnly = true
	tgtProf.ReadOnly = true

	res, err := s.worker.DataCompare(r.Context(), worker.DataCompareParams{
		RequestID:      firstString(strings.TrimSpace(req.RequestID), db.NewUUIDv7()),
		TenantUserID:   p.User.ID,
		SourceProfile:  srcProf,
		TargetProfile:  tgtProf,
		SourceDatabase: firstString(req.SourceDatabase, srcAsset.DBName),
		TargetDatabase: firstString(req.TargetDatabase, tgtAsset.DBName),
		SourceSchema:   strings.TrimSpace(req.SourceSchema),
		TargetSchema:   strings.TrimSpace(req.TargetSchema),
		SourceTable:    req.SourceTable,
		TargetTable:    req.TargetTable,
		Options:        req.Options,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_data_compare_failed", enrichWorkerError(tgtAsset, err))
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
	targetDB := firstString(req.Database, asset.DBName)
	deniedCols, rowFilters, _ := s.resolveUserDataPolicies(r.Context(), p, asset.ID, targetDB, req.Schema, req.Table)
	effectiveFilter := strings.TrimSpace(req.FilterExpression)
	if len(rowFilters) > 0 {
		rlsExpr := strings.Join(rowFilters, ") AND (")
		if effectiveFilter != "" {
			effectiveFilter = fmt.Sprintf("(%s) AND (%s)", rlsExpr, effectiveFilter)
		} else if len(rowFilters) == 1 {
			effectiveFilter = rowFilters[0]
		} else {
			effectiveFilter = "(" + rlsExpr + ")"
		}
	}

	tdRes, err := s.worker.TableData(r.Context(), worker.TableDataParams{
		RequestID:        firstString(strings.TrimSpace(req.RequestID), db.NewUUIDv7()),
		TenantUserID:     p.User.ID,
		Profile:          prof,
		Database:         targetDB,
		Schema:           req.Schema,
		Table:            req.Table,
		Kind:             req.Kind,
		PageSize:         pageSize,
		Offset:           offset,
		FilterExpression: effectiveFilter,
		Filters:          req.Filters,
		Order:            req.Order,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_table_data_failed", enrichWorkerError(asset, err))
		return
	}

	maskedRows, maskedCount, maskedCols, _ := s.applyDynamicMasking(r.Context(), p, asset, targetDB, req.Schema, tdRes.Columns, tdRes.Rows)
	maskedCount += applyColumnAccessMask(tdRes.Columns, maskedRows, deniedCols)
	tdRes.Rows = maskedRows
	if maskedCount > 0 && !p.IsSuperAdmin {
		tdRes.Editable = false
		tdRes.ReadOnlyReason = "当前角色存在字段脱敏策略，禁止直接行内编辑"
	}

	writeJSON(w, http.StatusOK, struct {
		worker.TableDataResult
		MaskedCount   int      `json:"maskedCount"`
		MaskedColumns []string `json:"maskedColumns,omitempty"`
	}{
		TableDataResult: tdRes,
		MaskedCount:     maskedCount,
		MaskedColumns:   maskedCols,
	})
}

func normalizeTableDataCommitChanges(raw json.RawMessage) json.RawMessage {
	if len(strings.TrimSpace(string(raw))) == 0 {
		return raw
	}
	var items []map[string]any
	if err := json.Unmarshal(raw, &items); err != nil {
		return raw
	}
	for _, item := range items {
		if item == nil {
			continue
		}
		if _, hasState := item["state"]; !hasState || strings.TrimSpace(fmt.Sprint(item["state"])) == "" {
			if rawOp, ok := item["op"].(string); ok {
				switch strings.ToLower(strings.TrimSpace(rawOp)) {
				case "insert", "inserted":
					item["state"] = "inserted"
				case "update", "updated", "modify", "modified":
					item["state"] = "modified"
				case "delete", "deleted":
					item["state"] = "deleted"
				case "clean":
					item["state"] = "clean"
				}
			}
		}
		if _, hasOriginal := item["original"]; !hasOriginal || item["original"] == nil {
			orig := make(map[string]any)
			if origRow, ok := item["originalRow"].(map[string]any); ok {
				for k, v := range origRow {
					orig[k] = v
				}
			}
			if pkMap, ok := item["primaryKey"].(map[string]any); ok {
				for k, v := range pkMap {
					if _, exists := orig[k]; !exists {
						orig[k] = v
					}
				}
			}
			if len(orig) > 0 {
				item["original"] = orig
			}
		}
	}
	encoded, err := json.Marshal(items)
	if err != nil {
		return raw
	}
	return encoded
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
	bgCommitNo := ""
	if !req.PreviewOnly {
		if bgSess, hasBG := s.activeBreakGlassFor(r.Context(), p.User.ID, asset.ID, firstString(req.Database, asset.DBName), req.Schema, "write"); hasBG {
			bgCommitNo = bgSess.SessionNo
		} else {
			if asset.ReadOnly || envPol.RequireTicket {
				writeError(w, http.StatusForbidden, "ticket_required", "当前环境或数据源配置要求写操作通过审批工单执行")
				return
			}
			canWriteScope, errCode, errMsg := s.rbac.CanDirectWriteAssetScope(r.Context(), p, asset, firstString(req.Database, asset.DBName), req.Schema)
			if !canWriteScope {
				writeError(w, http.StatusForbidden, errCode, errMsg)
				return
			}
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
		Changes:      normalizeTableDataCommitChanges(req.Changes),
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_data_commit_failed", enrichWorkerError(asset, err))
		return
	}
	if !req.PreviewOnly {
		auditRisk := riskForSQL(true, asset.EnvTier)
		if bgCommitNo != "" {
			auditRisk = "critical"
		}
		_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, asset.ID, asset.EnvTier, "query", "workbench_data_commit", auditRisk, clientIP(r), map[string]any{
			"database":     dbName,
			"schema":       req.Schema,
			"table":        req.Table,
			"inserted":     res.Inserted,
			"updated":      res.Updated,
			"deleted":      res.Deleted,
			"rolledBack":   res.RolledBack,
			"breakGlassNo": bgCommitNo,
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
	prof.ReadOnly = worker.EffectiveReadOnly(asset.DriverKey, true)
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
	writeJSON(w, http.StatusOK, ParseExplainPlan(asset.DriverKey, req.SQL, res))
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
	if engineFamilyForDriver(asset.DriverKey) != "sql" {
		return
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
	if lintDiags := s.sqllintDiagnostics(r.Context(), req.SQL, asset.EnvTier); len(lintDiags) > 0 {
		res.Diagnostics = append(res.Diagnostics, lintDiags...)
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
	case "statement-template":
		s.handleWorkbenchStatementTemplate(w, r)
	case "table-action-sql":
		s.handleWorkbenchTableActionSQL(w, r)
	case "export-result":
		s.handleWorkbenchExportResult(w, r)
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

func (s *Server) handleWorkbenchGlobalHistory(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	assetID := strings.TrimSpace(r.URL.Query().Get("assetId"))
	if assetID != "" {
		if _, ok := s.loadAuthorizedAsset(w, r, assetID, "", ""); !ok {
			return
		}
	}
	limit, offset := parseLimitOffset(r, 100)
	filter := db.AuditFilter{
		AssetID: assetID,
		OpKind:  "query",
		Limit:   limit,
		Offset:  offset,
	}
	if !rbac.CanManageAllAssets(p) {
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
	family := engineFamilyForDriver(asset.DriverKey)
	if family == "sql" {
		if errMsg := s.checkSQLGrantBoundaries(r.Context(), p, asset, targetDB, req.SQL); errMsg != "" {
			writeError(w, http.StatusForbidden, "asset_forbidden", errMsg)
			return
		}
	}
	envPol, _ := s.store.GetEnvPolicy(r.Context(), asset.EnvTier)

	var (
		cmdName string
		isWrite bool
		isDDL   bool
	)
	switch family {
	case "mongo":
		cmdName, isWrite, isDDL = classifyMongoCommand(req.SQL)
	case "search":
		cmdName, isWrite, isDDL = classifySearchCommand(req.SQL)
	case "mq":
		cmdName, isWrite, isDDL = classifyMQCommand(asset.DriverKey, req.SQL)
	case "config":
		cmdName, isWrite, isDDL = classifyConfigCommand(asset.DriverKey, req.SQL)
	case "graph":
		cmdName, isWrite, isDDL = classifyGraphCommand(asset.DriverKey, req.SQL)
	case "timeseries":
		cmdName, isWrite, isDDL = classifyTimeSeriesCommand(asset.DriverKey, req.SQL)
	default:
		isWrite = isWriteStatement(req.SQL)
		isDDL = isDDLStatement(req.SQL)
	}
	bgWriteNo := ""
	if isWrite {
		neededScope := "write"
		if isDDL {
			neededScope = "ddl"
		}
		if bgSess, hasBG := s.activeBreakGlassFor(r.Context(), p.User.ID, asset.ID, targetDB, req.Schema, neededScope); hasBG {
			bgWriteNo = bgSess.SessionNo
		} else {
			if asset.ReadOnly || envPol.RequireTicket {
				writeError(w, http.StatusForbidden, "ticket_required", "当前生产环境或只读数据源禁止直接写入，请提交变更工单审批执行")
				return
			}
			if isDDL {
				if (family == "sql" || family == "graph" || family == "timeseries") && !envPol.AllowDirectDDL {
					writeError(w, http.StatusForbidden, "ddl_forbidden", "当前环境禁止直接执行 DDL，请提交变更工单")
					return
				}
				canDDL, errCode, errMsg := s.rbac.CanDirectDDLAssetScope(r.Context(), p, asset, targetDB, req.Schema)
				if !canDDL {
					writeError(w, http.StatusForbidden, errCode, errMsg)
					return
				}
			} else {
				canWriteScope, errCode, errMsg := s.rbac.CanDirectWriteAssetScope(r.Context(), p, asset, targetDB, req.Schema)
				if !canWriteScope {
					writeError(w, http.StatusForbidden, errCode, errMsg)
					return
				}
			}
		}
	}

	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	prof.ReadOnly = worker.EffectiveReadOnly(asset.DriverKey, !isWrite)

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
		Schema:       strings.TrimSpace(req.Schema),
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

	// Layer 4 dynamic PII masking across primary result and multi-statement resultSets (asset tags + role rules + Break-Glass unmask).
	deniedCols, _, _ := s.resolveUserDataPolicies(r.Context(), p, asset.ID, targetDB, req.Schema, "")
	maskedRows, maskCount, maskedCols, bgUnmaskNo := s.applyDynamicMasking(r.Context(), p, asset, targetDB, req.Schema, qRes.Columns, qRes.Rows)
	maskCount += applyColumnAccessMask(qRes.Columns, maskedRows, deniedCols)
	qRes.Rows = maskedRows
	colSeen := make(map[string]bool, len(maskedCols))
	for _, mc := range maskedCols {
		colSeen[mc] = true
	}
	totalReturnedRows := int64(len(qRes.Rows))
	for i := range qRes.ResultSets {
		rsMasked, rsCount, rsCols, rsBG := s.applyDynamicMasking(r.Context(), p, asset, targetDB, req.Schema, qRes.ResultSets[i].Columns, qRes.ResultSets[i].Rows)
		rsCount += applyColumnAccessMask(qRes.ResultSets[i].Columns, rsMasked, deniedCols)
		qRes.ResultSets[i].Rows = rsMasked
		totalReturnedRows += int64(len(rsMasked))
		maskCount += rsCount
		for _, mc := range rsCols {
			if !colSeen[mc] {
				colSeen[mc] = true
				maskedCols = append(maskedCols, mc)
			}
		}
		if bgUnmaskNo == "" && rsBG != "" {
			bgUnmaskNo = rsBG
		}
	}
	s.recordExfiltrationCheck(r.Context(), p, asset, "query", totalReturnedRows, clientIP(r))
	effectiveBG := firstString(bgWriteNo, bgUnmaskNo)
	queryRisk := riskForSQL(isWrite, asset.EnvTier)
	if effectiveBG != "" {
		queryRisk = "critical"
	}

	if family != "sql" {
		auditModule := family
		auditPrefix := family
		if family == "mongo" {
			auditModule = "mongodb"
		}
		_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, asset.ID, asset.EnvTier, auditModule, auditPrefix+"_"+firstString(cmdName, "command"), riskForSQL(isWrite || isDDL, asset.EnvTier), clientIP(r), map[string]any{
			"database":     targetDB,
			"commandName":  cmdName,
			"isWrite":      isWrite,
			"isDDL":        isDDL,
			"payload":      truncateStr(req.SQL, 2000),
			"elapsedMs":    qRes.ElapsedMs,
			"maskCount":    maskCount,
			"breakGlassNo": effectiveBG,
		})
	} else {
		_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, asset.ID, asset.EnvTier, "query", "workbench_query", queryRisk, clientIP(r), map[string]any{
			"database":     targetDB,
			"sql":          truncateStr(req.SQL, 2000),
			"elapsedMs":    qRes.ElapsedMs,
			"maskCount":    maskCount,
			"breakGlassNo": effectiveBG,
		})
	}

	writeJSON(w, http.StatusOK, map[string]any{
		"requestId":     reqID,
		"result":        qRes,
		"maskCount":     maskCount,
		"maskedColumns": maskedCols,
		"envPolicy":     envPol,
		"breakGlassNo":  effectiveBG,
	})
}

func (s *Server) handleWorkbenchPolicyCheck(w http.ResponseWriter, r *http.Request) {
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
	appendSQLLintToPolicyCheck(&polRes, s.evaluateSQLLint(r.Context(), req.SQL, asset.EnvTier))
	rbRes, _ := s.worker.RollbackPlan(r.Context(), worker.RollbackPlanParams{
		Driver: asset.DriverKey,
		Schema: firstString(req.Schema, firstString(req.Database, asset.DBName)),
		SQL:    req.SQL,
	})
	writeJSON(w, http.StatusOK, map[string]any{
		"policy":       polRes,
		"rollbackPlan": rbRes,
	})
}

func engineFamilyForDriver(driverKey string) string {
	d := strings.ToLower(strings.TrimSpace(driverKey))
	switch {
	case d == "":
		return "sql"
	case strings.Contains(d, "mongo") || strings.Contains(d, "documentdb"):
		return "mongo"
	case strings.Contains(d, "redis") || strings.Contains(d, "valkey") || strings.Contains(d, "keydb") || strings.Contains(d, "dragonfly"):
		return "redis"
	case strings.Contains(d, "elastic") || strings.Contains(d, "opensearch"):
		return "search"
	case strings.Contains(d, "kafka") || strings.Contains(d, "rabbitmq") || strings.Contains(d, "rocketmq") ||
		strings.Contains(d, "pulsar") || strings.Contains(d, "nats") || strings.Contains(d, "activemq") ||
		strings.Contains(d, "servicebus") || strings.Contains(d, "mqtt"):
		return "mq"
	case strings.Contains(d, "nacos") || strings.Contains(d, "consul") || strings.Contains(d, "etcd") ||
		strings.Contains(d, "zookeeper") || d == "zk":
		return "config"
	case strings.Contains(d, "neo4j") || strings.Contains(d, "nebula"):
		return "graph"
	case strings.Contains(d, "influx") || strings.Contains(d, "tdengine") || strings.Contains(d, "prometheus"):
		return "timeseries"
	default:
		return "sql"
	}
}

func isMongoDriver(driverKey string) bool {
	return engineFamilyForDriver(driverKey) == "mongo"
}

func isSearchRestReadOnly(method, path string) bool {
	m := strings.ToUpper(strings.TrimSpace(method))
	if m == "" || m == "GET" || m == "HEAD" {
		return true
	}
	if m == "POST" {
		p := strings.ToLower(strings.TrimSpace(path))
		if qIdx := strings.IndexByte(p, '?'); qIdx >= 0 {
			p = p[:qIdx]
		}
		for _, suffix := range []string{"/_search", "/_count", "/_analyze", "/_msearch"} {
			if p == suffix || strings.HasSuffix(p, suffix) {
				return true
			}
		}
	}
	return false
}

func classifySearchCommand(raw string) (cmdName string, isWrite bool, isDDL bool) {
	trimmed := strings.TrimSpace(raw)
	if trimmed == "" {
		return "", false, false
	}
	var obj map[string]any
	if err := json.Unmarshal([]byte(trimmed), &obj); err != nil {
		return "", true, false
	}
	op, _ := obj["operation"].(string)
	opTrim := strings.TrimSpace(op)
	switch opTrim {
	case "clusterHealth", "clusterStats", "nodes", "shards", "indexSettings", "indexStats", "indexTemplates", "getDocument", "search":
		return opTrim, false, false
	case "rest":
		method, _ := obj["method"].(string)
		path, _ := obj["path"].(string)
		return "rest", !isSearchRestReadOnly(method, path), false
	case "createIndex", "deleteIndex", "updateIndexSettings", "updateIndexMapping",
		"openIndex", "closeIndex", "reindex", "updateAliases", "putIndexTemplate", "deleteIndexTemplate":
		return opTrim, true, true
	case "indexDocument", "updateDocument", "deleteDocument", "bulk":
		return opTrim, true, false
	default:
		return opTrim, true, false
	}
}

func classifyMQCommand(driverKey, raw string) (cmdName string, isWrite bool, isDDL bool) {
	trimmed := strings.TrimSpace(raw)
	if trimmed == "" {
		return "", false, false
	}
	var obj map[string]any
	if err := json.Unmarshal([]byte(trimmed), &obj); err != nil {
		return "", true, false
	}
	d := strings.ToLower(strings.TrimSpace(driverKey))
	op, _ := obj["operation"].(string)
	res, _ := obj["resource"].(string)
	cmd := strings.ToLower(strings.TrimSpace(firstString(op, res)))
	switch {
	case strings.Contains(d, "kafka"):
		switch cmd {
		case "status", "topics", "partitions", "groups", "lag", "preview", "subscribe":
			return cmd, false, false
		case "publish":
			return cmd, true, false
		case "create_topic", "delete_topic":
			return cmd, true, true
		default:
			return cmd, true, false
		}
	case strings.Contains(d, "rabbitmq"):
		switch cmd {
		case "overview", "vhosts", "queues", "exchanges", "bindings", "consumers", "subscribe":
			return cmd, false, false
		case "publish", "messages":
			return cmd, true, false
		default:
			return cmd, true, false
		}
	default:
		switch cmd {
		case "status", "overview", "topics", "queues", "subscriptions", "consumers", "groups", "preview", "subscribe", "info", "list", "peek":
			return cmd, false, false
		case "create", "delete":
			return cmd, true, true
		default:
			return cmd, true, false
		}
	}
}

func classifyConfigCommand(driverKey, raw string) (cmdName string, isWrite bool, isDDL bool) {
	trimmed := strings.TrimSpace(raw)
	if trimmed == "" {
		return "", false, false
	}
	var obj map[string]any
	if err := json.Unmarshal([]byte(trimmed), &obj); err != nil {
		return "", true, false
	}
	d := strings.ToLower(strings.TrimSpace(driverKey))
	op, _ := obj["operation"].(string)
	cmd := strings.TrimSpace(op)
	low := strings.ToLower(cmd)
	switch {
	case strings.Contains(d, "etcd"):
		switch low {
		case "status", "memberstatus", "health", "get", "getrevision", "prefix", "keys", "watch":
			return cmd, false, false
		case "create", "update", "delete", "createdirectory", "deletedirectory":
			return cmd, true, false
		default:
			return cmd, true, false
		}
	case strings.Contains(d, "zookeeper") || d == "zk":
		switch low {
		case "stat", "get", "children", "acl", "watch", "watchchildren", "service", "sync":
			return cmd, false, false
		case "create", "set", "delete", "setacl":
			return cmd, true, false
		default:
			return cmd, true, false
		}
	case strings.Contains(d, "nacos"):
		switch low {
		case "namespaces", "info", "services", "namespace", "configs", "config", "history":
			return cmd, false, false
		case "createconfig", "updateconfig", "deleteconfig", "renameconfig", "createnamespace", "updatenamespace", "deletenamespace":
			return cmd, true, false
		default:
			return cmd, true, false
		}
	case strings.Contains(d, "consul"):
		switch low {
		case "status", "overview", "get", "keys", "list", "services", "nodes", "health":
			return cmd, false, false
		case "put", "set", "delete", "txn":
			return cmd, true, false
		default:
			return cmd, true, false
		}
	default:
		return cmd, true, false
	}
}

func tokenizeGraphOrTSKeywords(input string) []string {
	var tokens []string
	var cur strings.Builder
	inSingle, inDouble, inBacktick := false, false, false
	flush := func() {
		if cur.Len() > 0 {
			tokens = append(tokens, strings.ToUpper(cur.String()))
			cur.Reset()
		}
	}
	for i := 0; i < len(input); i++ {
		ch := input[i]
		if inSingle {
			if ch == '\\' && i+1 < len(input) {
				i++
			} else if ch == '\'' {
				inSingle = false
			}
			continue
		}
		if inDouble {
			if ch == '\\' && i+1 < len(input) {
				i++
			} else if ch == '"' {
				inDouble = false
			}
			continue
		}
		if inBacktick {
			if ch == '`' {
				inBacktick = false
			}
			continue
		}
		if ch == '\'' {
			flush()
			inSingle = true
			continue
		}
		if ch == '"' {
			flush()
			inDouble = true
			continue
		}
		if ch == '`' {
			flush()
			inBacktick = true
			continue
		}
		if (ch == '/' && i+1 < len(input) && input[i+1] == '/') || (ch == '-' && i+1 < len(input) && input[i+1] == '-') {
			flush()
			for i < len(input) && input[i] != '\n' {
				i++
			}
			continue
		}
		if ch == '/' && i+1 < len(input) && input[i+1] == '*' {
			flush()
			i += 2
			for i+1 < len(input) && !(input[i] == '*' && input[i+1] == '/') {
				i++
			}
			if i+1 < len(input) {
				i++
			}
			continue
		}
		if (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' {
			cur.WriteByte(ch)
		} else {
			flush()
		}
	}
	flush()
	return tokens
}

func classifyGraphCommand(driverKey, raw string) (cmdName string, isWrite bool, isDDL bool) {
	tokens := tokenizeGraphOrTSKeywords(raw)
	if len(tokens) == 0 {
		return "", false, false
	}
	cmdName = strings.ToLower(tokens[0])
	writeSet := map[string]bool{
		"CREATE": true, "MERGE": true, "DELETE": true, "DETACH": true,
		"SET": true, "REMOVE": true, "DROP": true, "INSERT": true,
		"UPDATE": true, "UPSERT": true, "ALTER": true, "ADD": true,
		"CLEAR": true, "SUBMIT": true, "REBUILD": true,
	}
	for _, tk := range tokens {
		if writeSet[tk] {
			isWrite = true
			break
		}
	}
	ddlSecond := map[string]bool{
		"SPACE": true, "TAG": true, "EDGE": true, "INDEX": true, "CONSTRAINT": true,
	}
	for i := 0; i+1 < len(tokens); i++ {
		if (tokens[i] == "CREATE" || tokens[i] == "DROP" || tokens[i] == "ALTER") && ddlSecond[tokens[i+1]] {
			isDDL = true
			isWrite = true
			break
		}
	}
	_ = driverKey
	return cmdName, isWrite, isDDL
}

func classifyTimeSeriesCommand(driverKey, raw string) (cmdName string, isWrite bool, isDDL bool) {
	trimmed := strings.TrimSpace(raw)
	if trimmed == "" {
		return "", false, false
	}
	var obj map[string]any
	if json.Unmarshal([]byte(trimmed), &obj) == nil {
		op, _ := obj["operation"].(string)
		low := strings.ToLower(strings.TrimSpace(op))
		if low == "query" || low == "queryrange" {
			return op, false, false
		}
	}
	if strings.Contains(strings.ToLower(driverKey), "prometheus") {
		return "promql", false, false
	}
	tokens := tokenizeGraphOrTSKeywords(trimmed)
	if len(tokens) == 0 {
		return "", false, false
	}
	first := tokens[0]
	cmdName = strings.ToLower(first)
	switch first {
	case "SELECT", "SHOW", "DESCRIBE", "DESC", "EXPLAIN", "FROM", "BUCKETS", "IMPORT":
		return cmdName, false, false
	case "CREATE", "DROP", "ALTER", "TRUNCATE":
		return cmdName, true, true
	case "INSERT", "DELETE", "UPDATE":
		return cmdName, true, false
	default:
		return cmdName, true, false
	}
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
