package httpapi

import (
	"context"
	"encoding/json"
	"net/http"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func (s *Server) webSyncWorker(w http.ResponseWriter) (worker.WebSyncClient, bool) {
	ws, ok := s.worker.(worker.WebSyncClient)
	if !ok {
		writeError(w, http.StatusNotImplemented, "worker_capability_missing", "当前 Worker 不支持该扩展能力")
		return nil, false
	}
	return ws, true
}

func (s *Server) handleWorkbenchExportDictionary(w http.ResponseWriter, r *http.Request) {
	ws, ok := s.webSyncWorker(w)
	if !ok {
		return
	}
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		Database string `json:"database"`
		Schema   string `json:"schema"`
	}
	_ = decodeJSON(r, &req)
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
	res, err := ws.ExportDictionary(r.Context(), worker.ExportDictionaryParams{
		TenantUserID: p.User.ID,
		Profile:      prof,
		Database:     prof.Database,
		Schema:       strings.TrimSpace(req.Schema),
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "export_dictionary_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchFullTextSearch(w http.ResponseWriter, r *http.Request) {
	ws, ok := s.webSyncWorker(w)
	if !ok {
		return
	}
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		Database           string   `json:"database"`
		Schema             string   `json:"schema"`
		Tables             []string `json:"tables"`
		Query              string   `json:"query"`
		Mode               string   `json:"mode"`
		CaseSensitive      bool     `json:"caseSensitive"`
		ColumnScope        string   `json:"columnScope"`
		MaxMatchesPerTable int      `json:"maxMatchesPerTable"`
		MaxTotalMatches    int      `json:"maxTotalMatches"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.Query) == "" {
		writeError(w, http.StatusBadRequest, "bad_request", "搜索关键词不能为空")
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
	res, err := ws.FullTextSearch(r.Context(), worker.FullTextSearchParams{
		TenantUserID:       p.User.ID,
		Profile:            prof,
		Database:           prof.Database,
		Schema:             strings.TrimSpace(req.Schema),
		Tables:             req.Tables,
		Query:              req.Query,
		Mode:               req.Mode,
		CaseSensitive:      req.CaseSensitive,
		ColumnScope:        req.ColumnScope,
		MaxMatchesPerTable: req.MaxMatchesPerTable,
		MaxTotalMatches:    req.MaxTotalMatches,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "fulltext_search_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchRenameNamespacePlan(w http.ResponseWriter, r *http.Request) {
	ws, ok := s.webSyncWorker(w)
	if !ok {
		return
	}
	p, _ := rbac.FromContext(r.Context())
	var req worker.RenameNamespaceParams
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.OldName) == "" || strings.TrimSpace(req.NewName) == "" {
		writeError(w, http.StatusBadRequest, "bad_request", "原名称与新名称不能为空")
		return
	}
	asset, ok := s.loadAuthorizedAssetScope(w, r, r.PathValue("assetId"), req.OldName, "", "")
	if !ok {
		return
	}
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	prof.ReadOnly = true
	req.TenantUserID = p.User.ID
	req.Profile = prof
	res, err := ws.RenameNamespacePlan(r.Context(), req)
	if err != nil {
		writeError(w, http.StatusBadGateway, "rename_plan_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchRenameNamespaceExecute(w http.ResponseWriter, r *http.Request) {
	ws, ok := s.webSyncWorker(w)
	if !ok {
		return
	}
	p, _ := rbac.FromContext(r.Context())
	var req worker.RenameNamespaceParams
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if !req.Confirmed {
		writeError(w, http.StatusBadRequest, "confirmation_required", "请先二次确认命名空间重命名操作")
		return
	}
	if strings.TrimSpace(req.OldName) == "" || strings.TrimSpace(req.NewName) == "" {
		writeError(w, http.StatusBadRequest, "bad_request", "原名称与新名称不能为空")
		return
	}
	asset, ok := s.loadAuthorizedAssetScope(w, r, r.PathValue("assetId"), req.OldName, "", "")
	if !ok {
		return
	}
	envPol, _ := s.store.GetEnvPolicy(r.Context(), asset.EnvTier)
	if _, hasBG := s.activeBreakGlassFor(r.Context(), p.User.ID, asset.ID, req.OldName, "", "ddl"); !hasBG {
		if asset.ReadOnly || envPol.RequireTicket || !envPol.AllowDirectDDL {
			writeError(w, http.StatusForbidden, "ticket_required", "生产环境或只读数据源禁止直接重命名，请提交变更工单")
			return
		}
		if canDDL, errCode, errMsg := s.rbac.CanDirectDDLAssetScope(r.Context(), p, asset, req.OldName, ""); !canDDL {
			writeError(w, http.StatusForbidden, errCode, errMsg)
			return
		}
	}
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	prof.ReadOnly = false
	req.TenantUserID = p.User.ID
	req.Profile = prof
	res, err := ws.RenameNamespaceExecute(r.Context(), req)
	if err != nil {
		writeError(w, http.StatusBadGateway, "rename_execute_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchColumnImpact(w http.ResponseWriter, r *http.Request) {
	ws, ok := s.webSyncWorker(w)
	if !ok {
		return
	}
	p, _ := rbac.FromContext(r.Context())
	var req worker.ColumnImpactParams
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.Table) == "" || strings.TrimSpace(req.Column) == "" {
		writeError(w, http.StatusBadRequest, "bad_request", "表名和字段名不能为空")
		return
	}
	asset, ok := s.loadAuthorizedAssetScope(w, r, r.PathValue("assetId"), req.Database, req.Schema, req.Table)
	if !ok {
		return
	}
	req.TenantUserID = p.User.ID
	req.ConnectionID = asset.ID
	req.Driver = asset.DriverKey
	req.Database = firstString(req.Database, asset.DBName)
	res, err := ws.ColumnImpact(r.Context(), req)
	if err != nil {
		writeError(w, http.StatusBadGateway, "column_impact_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchBatchObjectSQL(w http.ResponseWriter, r *http.Request) {
	ws, ok := s.webSyncWorker(w)
	if !ok {
		return
	}
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		Database   string   `json:"database"`
		Schema     string   `json:"schema"`
		ObjectKind string   `json:"objectKind"`
		Action     string   `json:"action"`
		Names      []string `json:"names"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if len(req.Names) == 0 || len(req.Names) > 200 {
		writeError(w, http.StatusBadRequest, "bad_request", "names 必须包含 1 到 200 个对象")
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
	res, err := ws.BatchObjectSQL(r.Context(), worker.BatchObjectSQLParams{
		TenantUserID: p.User.ID,
		Profile:      prof,
		Schema:       strings.TrimSpace(req.Schema),
		ObjectKind:   firstString(req.ObjectKind, "table"),
		Action:       firstString(req.Action, "drop"),
		Names:        req.Names,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "batch_object_sql_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchProfileResult(w http.ResponseWriter, r *http.Request) {
	ws, ok := s.webSyncWorker(w)
	if !ok {
		return
	}
	var req worker.ProfileResultParams
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if len(req.Columns) == 0 {
		writeError(w, http.StatusBadRequest, "bad_request", "columns 不能为空")
		return
	}
	res, err := ws.ProfileResult(r.Context(), req)
	if err != nil {
		writeError(w, http.StatusBadGateway, "profile_result_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchEsClearIndex(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		Index     string `json:"index"`
		Confirmed bool   `json:"confirmed"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	idx := strings.TrimSpace(req.Index)
	if idx == "" {
		writeError(w, http.StatusBadRequest, "bad_request", "索引名不能为空")
		return
	}
	if !req.Confirmed {
		writeError(w, http.StatusBadRequest, "confirmation_required", "清空索引前必须二次确认")
		return
	}
	asset, ok := s.loadAuthorizedAssetScope(w, r, r.PathValue("assetId"), idx, "", "")
	if !ok {
		return
	}
	envPol, _ := s.store.GetEnvPolicy(r.Context(), asset.EnvTier)
	if asset.ReadOnly || envPol.RequireTicket {
		writeError(w, http.StatusForbidden, "ticket_required", "生产环境或只读集群禁止直接清空索引，请提交变更工单")
		return
	}
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	prof.ReadOnly = false
	body, _ := json.Marshal(map[string]any{"query": map[string]any{"match_all": map[string]any{}}})
	cmd := "POST /" + idx + "/_delete_by_query\n" + string(body)
	res, err := s.worker.Query(r.Context(), worker.QueryParams{
		RequestID:    db.NewUUIDv7(),
		TenantUserID: p.User.ID,
		Profile:      prof,
		SQL:          cmd,
		Limits:       worker.QueryLimits{MaxRows: 50, MaxBytes: 1 << 20, MaxCellBytes: 64 << 10},
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "es_clear_index_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"cleared": true, "index": idx, "result": res})
}

func (s *Server) handleAssetChangeExpiredPassword(w http.ResponseWriter, r *http.Request) {
	ws, ok := s.webSyncWorker(w)
	if !ok {
		return
	}
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		OldPassword     string `json:"oldPassword"`
		NewPassword     string `json:"newPassword"`
		ConfirmPassword string `json:"confirmPassword"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if req.NewPassword == "" || req.NewPassword != req.ConfirmPassword {
		writeError(w, http.StatusBadRequest, "invalid_password", "两次输入的新密码不一致或为空")
		return
	}
	asset, ok := s.loadAuthorizedAssetScope(w, r, r.PathValue("assetId"), "", "", "")
	if !ok {
		return
	}
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	res, err := ws.ChangeExpiredPassword(r.Context(), worker.ChangeExpiredPasswordParams{
		TenantUserID:    p.User.ID,
		Profile:         prof,
		OldPassword:     req.OldPassword,
		NewPassword:     req.NewPassword,
		ConfirmPassword: req.ConfirmPassword,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "change_password_failed", err.Error())
		return
	}
	if res.Succeeded {
		var sec map[string]any
		if asset.SecretBlob != "" {
			_ = s.vault.DecryptJSON(asset.SecretBlob, &sec)
		}
		if sec == nil {
			sec = map[string]any{}
		}
		sec["password"] = req.NewPassword
		if enc, encErr := s.vault.EncryptJSON(sec); encErr == nil {
			_ = s.updateAssetEncryptedPassword(r.Context(), asset, enc)
		}
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) updateAssetEncryptedPassword(ctx context.Context, asset db.Asset, enc string) error {
	asset.SecretBlob = enc
	asset.HasSecret = true
	return s.store.UpdateAsset(ctx, asset)
}

func (s *Server) handleSQLConvertProcedural(w http.ResponseWriter, r *http.Request) {
	ws, ok := s.webSyncWorker(w)
	if !ok {
		return
	}
	var req worker.ConvertProceduralParams
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.SQL) == "" {
		writeError(w, http.StatusBadRequest, "empty_sql", "过程脚本不能为空")
		return
	}
	res, err := ws.ConvertProcedural(r.Context(), req)
	if err != nil {
		writeError(w, http.StatusBadGateway, "convert_procedural_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}
