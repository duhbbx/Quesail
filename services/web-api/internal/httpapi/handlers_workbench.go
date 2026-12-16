package httpapi

import (
	"encoding/json"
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

func (s *Server) handleWorkbenchQuery(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		Database string `json:"database"`
		SQL      string `json:"sql"`
		MaxRows  int    `json:"maxRows"`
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
	qRes, err := s.worker.Query(r.Context(), worker.QueryParams{
		RequestID:    db.NewUUIDv7(),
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

	// Layer 4 dynamic PII masking.
	maskedRows, maskCount := rbac.MaskQueryRows(qRes.Columns, qRes.Rows, p.MaskingRules)
	qRes.Rows = maskedRows

	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, asset.ID, asset.EnvTier, "query", "workbench_query", riskForSQL(isWrite, asset.EnvTier), clientIP(r), map[string]any{
		"database":  firstString(req.Database, asset.DBName),
		"sql":       truncateStr(req.SQL, 2000),
		"elapsedMs": qRes.ElapsedMs,
		"maskCount": maskCount,
	})

	writeJSON(w, http.StatusOK, map[string]any{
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
