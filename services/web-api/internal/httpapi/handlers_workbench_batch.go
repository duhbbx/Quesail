package httpapi

import (
	"net/http"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func (s *Server) handleWorkbenchTableChildBatch(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		Database string   `json:"database"`
		Schema   string   `json:"schema"`
		Table    string   `json:"table"`
		Kind     string   `json:"kind"`
		Names    []string `json:"names"`
		Action   string   `json:"action"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	table := strings.TrimSpace(req.Table)
	kind := strings.TrimSpace(req.Kind)
	action := strings.ToLower(strings.TrimSpace(req.Action))
	if table == "" {
		writeError(w, http.StatusBadRequest, "bad_request", "表名不能为空")
		return
	}
	if kind != "index" && kind != "foreignKey" {
		writeError(w, http.StatusBadRequest, "bad_request", "kind 仅支持 index 或 foreignKey")
		return
	}
	if len(req.Names) == 0 || len(req.Names) > 128 {
		writeError(w, http.StatusBadRequest, "bad_request", "names 必须包含 1 到 128 个对象")
		return
	}
	switch action {
	case "ddl_create", "ddl_alter", "ddl_drop", "drop":
	default:
		writeError(w, http.StatusBadRequest, "bad_request", "不支持的批量操作类型")
		return
	}

	asset, ok := s.loadAuthorizedAssetScope(w, r, r.PathValue("assetId"), req.Database, req.Schema, table)
	if !ok {
		return
	}
	targetDB := firstString(req.Database, asset.DBName)
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}

	isDrop := action == "drop"
	bgNo := ""
	if isDrop {
		envPol, _ := s.store.GetEnvPolicy(r.Context(), asset.EnvTier)
		if bgSess, hasBG := s.activeBreakGlassFor(r.Context(), p.User.ID, asset.ID, targetDB, req.Schema, "ddl"); hasBG {
			bgNo = bgSess.SessionNo
		} else {
			if asset.ReadOnly || envPol.RequireTicket {
				writeError(w, http.StatusForbidden, "ticket_required", "当前生产环境或只读数据源禁止直接批量删除对象，请提交变更工单")
				return
			}
			if !envPol.AllowDirectDDL {
				writeError(w, http.StatusForbidden, "ddl_forbidden", "当前环境禁止直接执行 DDL，请提交变更工单")
				return
			}
			canDDL, errCode, errMsg := s.rbac.CanDirectDDLAssetScope(r.Context(), p, asset, targetDB, req.Schema)
			if !canDDL {
				writeError(w, http.StatusForbidden, errCode, errMsg)
				return
			}
		}
		prof.ReadOnly = false
	} else {
		prof.ReadOnly = true
	}

	res, err := s.worker.TableChildBatch(r.Context(), worker.TableChildBatchParams{
		RequestID:    db.NewUUIDv7(),
		TenantUserID: p.User.ID,
		Profile:      prof,
		Database:     targetDB,
		Schema:       strings.TrimSpace(req.Schema),
		Table:        table,
		Kind:         kind,
		Names:        req.Names,
		Action:       action,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_batch_failed", enrichWorkerError(asset, err))
		return
	}
	if isDrop {
		s.clearWarmThrottle(asset.ID)
		_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, asset.ID, asset.EnvTier, "ddl", "table_child_batch_drop", riskForSQL(true, asset.EnvTier), clientIP(r), map[string]any{
			"database":     targetDB,
			"schema":       req.Schema,
			"table":        table,
			"kind":         kind,
			"names":        req.Names,
			"removed":      res.Removed,
			"rolledBack":   res.RolledBack,
			"breakGlassNo": bgNo,
		})
	}
	writeJSON(w, http.StatusOK, res)
}
