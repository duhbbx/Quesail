package httpapi

import (
	"net/http"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func (s *Server) handleWorkbenchScanPII(w http.ResponseWriter, r *http.Request) {
	ws, ok := s.webSyncWorker(w)
	if !ok {
		return
	}
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		Database           string `json:"database"`
		Schema             string `json:"schema"`
		SampleRowsPerTable int    `json:"sampleRowsPerTable"`
		MaxTables          int    `json:"maxTables"`
		ScanPII            *bool  `json:"scanPii"`
		ScanSecrets        *bool  `json:"scanSecrets"`
		CustomRegex        string `json:"customRegex"`
		CustomRuleLabel    string `json:"customRuleLabel"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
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
	prof.Database = firstString(req.Database, asset.DBName)
	prof.ReadOnly = true
	scanPII := true
	if req.ScanPII != nil {
		scanPII = *req.ScanPII
	}
	scanSecrets := true
	if req.ScanSecrets != nil {
		scanSecrets = *req.ScanSecrets
	}
	res, err := ws.ScanPII(r.Context(), worker.ScanPIIParams{
		TenantUserID:       p.User.ID,
		Profile:            prof,
		Schema:             strings.TrimSpace(req.Schema),
		SampleRowsPerTable: req.SampleRowsPerTable,
		MaxTables:          req.MaxTables,
		ScanPII:            scanPII,
		ScanSecrets:        scanSecrets,
		CustomRegex:        strings.TrimSpace(req.CustomRegex),
		CustomRuleLabel:    strings.TrimSpace(req.CustomRuleLabel),
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "scan_pii_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchObjectStorage(w http.ResponseWriter, r *http.Request) {
	ws, ok := s.webSyncWorker(w)
	if !ok {
		return
	}
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		Action  string `json:"action"`
		Bucket  string `json:"bucket"`
		Prefix  string `json:"prefix"`
		Key     string `json:"key"`
		MaxKeys int    `json:"maxKeys"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	action := strings.ToLower(strings.TrimSpace(req.Action))
	if action == "" {
		action = "list_buckets"
	}
	asset, ok := s.loadAuthorizedAssetScope(w, r, r.PathValue("assetId"), req.Bucket, "", "")
	if !ok {
		return
	}
	envPol, _ := s.store.GetEnvPolicy(r.Context(), asset.EnvTier)
	if (action == "delete" || action == "put" || action == "upload") && (asset.ReadOnly || envPol.RequireTicket) {
		writeError(w, http.StatusForbidden, "ticket_required", "生产环境或只读对象存储禁止直接写入或删除")
		return
	}
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	prof.ReadOnly = asset.ReadOnly || envPol.RequireTicket
	res, err := ws.ObjectStorageOp(r.Context(), worker.ObjectStorageOpParams{
		TenantUserID: p.User.ID,
		Profile:      prof,
		Action:       action,
		Bucket:       strings.TrimSpace(req.Bucket),
		Prefix:       strings.TrimSpace(req.Prefix),
		Key:          strings.TrimSpace(req.Key),
		MaxKeys:      req.MaxKeys,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "object_storage_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchVectorOp(w http.ResponseWriter, r *http.Request) {
	ws, ok := s.webSyncWorker(w)
	if !ok {
		return
	}
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		Action      string         `json:"action"`
		Collection  string         `json:"collection"`
		TopK        int            `json:"topK"`
		Command     map[string]any `json:"command"`
		CommandText string         `json:"commandText"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	asset, ok := s.loadAuthorizedAssetScope(w, r, r.PathValue("assetId"), "", "", req.Collection)
	if !ok {
		return
	}
	envPol, _ := s.store.GetEnvPolicy(r.Context(), asset.EnvTier)
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	prof.ReadOnly = asset.ReadOnly || envPol.RequireTicket
	res, err := ws.VectorOp(r.Context(), worker.VectorOpParams{
		TenantUserID: p.User.ID,
		Profile:      prof,
		Action:       strings.TrimSpace(req.Action),
		Collection:   strings.TrimSpace(req.Collection),
		TopK:         req.TopK,
		Command:      req.Command,
		CommandText:  req.CommandText,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "vector_op_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchSQLOverride(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		Action             string `json:"action"`
		Database           string `json:"database"`
		Schema             string `json:"schema"`
		SQL                string `json:"sql"`
		Cursor             int    `json:"cursor"`
		MaxItems           int    `json:"maxItems"`
		DialectOverride    string `json:"dialectOverride"`
		IndentCaseBranches *bool  `json:"indentCaseBranches"`
		AlignCaseWhen      *bool  `json:"alignCaseWhen"`
		CaseWhenIndent     string `json:"caseWhenIndent"`
		CaseThenStyle      string `json:"caseThenStyle"`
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
	prof.Database = targetDB
	driver := firstString(strings.TrimSpace(req.DialectOverride), asset.DriverKey)
	switch strings.ToLower(strings.TrimSpace(req.Action)) {
	case "format":
		res, fmtErr := s.worker.FormatSQL(r.Context(), worker.FormatSQLParams{
			Driver:             driver,
			SQL:                req.SQL,
			DialectOverride:    strings.TrimSpace(req.DialectOverride),
			IndentCaseBranches: req.IndentCaseBranches,
			AlignCaseWhen:      req.AlignCaseWhen,
			CaseWhenIndent:     strings.TrimSpace(req.CaseWhenIndent),
			CaseThenStyle:      strings.TrimSpace(req.CaseThenStyle),
		})
		if fmtErr != nil {
			writeError(w, http.StatusBadGateway, "format_sql_failed", fmtErr.Error())
			return
		}
		writeJSON(w, http.StatusOK, res)
	case "diagnose":
		res, diagErr := s.worker.DiagnoseSQL(r.Context(), worker.DiagnoseSQLParams{
			Driver:          driver,
			Database:        targetDB,
			Schema:          req.Schema,
			SQL:             req.SQL,
			TenantUserID:    p.User.ID,
			ConnectionID:    asset.ID,
			Profile:         &prof,
			DialectOverride: strings.TrimSpace(req.DialectOverride),
		})
		if diagErr != nil {
			writeError(w, http.StatusBadGateway, "diagnose_sql_failed", diagErr.Error())
			return
		}
		writeJSON(w, http.StatusOK, res)
	case "complete":
		res, cmpErr := s.worker.CompleteSQL(r.Context(), worker.CompleteSQLParams{
			Driver:          driver,
			Database:        targetDB,
			Schema:          req.Schema,
			SQL:             req.SQL,
			Cursor:          req.Cursor,
			MaxItems:        req.MaxItems,
			TenantUserID:    p.User.ID,
			ConnectionID:    asset.ID,
			Profile:         &prof,
			DialectOverride: strings.TrimSpace(req.DialectOverride),
		})
		if cmpErr != nil {
			writeError(w, http.StatusBadGateway, "complete_sql_failed", cmpErr.Error())
			return
		}
		writeJSON(w, http.StatusOK, res)
	case "symbol":
		res, symErr := s.worker.SymbolInfo(r.Context(), worker.SymbolInfoParams{
			Driver:          driver,
			Database:        targetDB,
			Schema:          req.Schema,
			SQL:             req.SQL,
			Cursor:          req.Cursor,
			TenantUserID:    p.User.ID,
			ConnectionID:    asset.ID,
			Profile:         &prof,
			DialectOverride: strings.TrimSpace(req.DialectOverride),
		})
		if symErr != nil {
			writeError(w, http.StatusBadGateway, "symbol_info_failed", symErr.Error())
			return
		}
		writeJSON(w, http.StatusOK, res)
	default:
		writeError(w, http.StatusBadRequest, "bad_action", "仅支持 format / diagnose / complete / symbol")
	}
}
