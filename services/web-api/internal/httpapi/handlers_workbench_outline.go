package httpapi

import (
	"net/http"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/worker"
)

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

func (s *Server) handleWorkbenchOutlineSQL(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeError(w, http.StatusMethodNotAllowed, "method_not_allowed", "仅支持 POST 请求")
		return
	}
	var req struct {
		Driver string `json:"driver"`
		SQL    string `json:"sql"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	if strings.TrimSpace(req.SQL) == "" {
		writeJSON(w, http.StatusOK, worker.OutlineSQLResult{
			Roots: []worker.OutlineSQLNode{},
			Folds: []worker.OutlineSQLFold{},
		})
		return
	}
	driver := strings.TrimSpace(req.Driver)
	if driver == "" {
		driver = asset.DriverKey
	}
	res, err := s.worker.OutlineSQL(r.Context(), worker.OutlineSQLParams{
		Driver: driver,
		SQL:    req.SQL,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_outline_sql_failed", err.Error())
		return
	}
	if res.Roots == nil {
		res.Roots = []worker.OutlineSQLNode{}
	}
	if res.Folds == nil {
		res.Folds = []worker.OutlineSQLFold{}
	}
	writeJSON(w, http.StatusOK, res)
}
