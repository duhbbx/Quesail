package httpapi

import (
	"net/http"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func (s *Server) handleWorkbenchExportResult(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		RequestID   string                     `json:"requestId"`
		Database    string                     `json:"database"`
		Schema      string                     `json:"schema"`
		TableName   string                     `json:"tableName"`
		SheetName   string                     `json:"sheetName"`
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
		SheetName:    strings.TrimSpace(req.SheetName),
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
