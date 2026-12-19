package httpapi

import (
	"context"
	"net/http"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func (s *Server) registerOlapOpsRoutes(mux *http.ServeMux) {
	mux.HandleFunc("POST /api/v1/workbench/{assetId}/olap/overview", s.rbac.Middleware("query:read", s.handleOlapOverview))
}

func detectOlapEngine(driverKey string) string {
	d := strings.ToLower(driverKey)
	if strings.Contains(d, "clickhouse") {
		return "clickhouse"
	}
	if strings.Contains(d, "doris") {
		return "doris"
	}
	if strings.Contains(d, "starrocks") {
		return "starrocks"
	}
	return "generic_olap"
}

func olapQueriesForEngine(engine string) map[string]string {
	switch engine {
	case "clickhouse":
		return map[string]string{
			"partitions":        "SELECT database, table, partition, sum(rows) AS rows, formatReadableSize(sum(bytes_on_disk)) AS size FROM system.parts WHERE active = 1 GROUP BY database, table, partition ORDER BY sum(bytes_on_disk) DESC LIMIT 50",
			"merges":            "SELECT database, table, elapsed, progress, num_parts, total_size_bytes_compressed FROM system.merges LIMIT 30",
			"materializedViews": "SELECT database, name, engine, as_select FROM system.tables WHERE engine LIKE '%MaterializedView%' LIMIT 50",
			"loadJobs":          "SELECT query_id, user, query_duration_ms, read_rows, written_rows FROM system.query_log WHERE type = 'QueryFinish' AND query_kind = 'Insert' ORDER BY event_time DESC LIMIT 30",
		}
	case "doris", "starrocks":
		return map[string]string{
			"partitions":        "SHOW PARTITIONS FROM information_schema.tables LIMIT 1",
			"merges":            "SHOW BACKENDS",
			"materializedViews": "SHOW MATERIALIZED VIEWS",
			"loadJobs":          "SHOW LOAD ORDER BY CreateTime DESC LIMIT 30",
		}
	default:
		return map[string]string{
			"partitions":        "SELECT table_schema, table_name, table_rows FROM information_schema.tables LIMIT 50",
			"merges":            "",
			"materializedViews": "",
			"loadJobs":          "",
		}
	}
}

func (s *Server) handleOlapOverview(w http.ResponseWriter, r *http.Request) {
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	engine := detectOlapEngine(asset.DriverKey)
	queries := olapQueriesForEngine(engine)
	results := map[string]any{}
	notes := map[string]string{}

	if s.worker == nil {
		for k := range queries {
			results[k] = map[string]any{"columns": []string{}, "rows": [][]any{}}
			notes[k] = "worker 未启动"
		}
		writeJSON(w, http.StatusOK, map[string]any{"engine": engine, "sections": results, "notes": notes})
		return
	}
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	ctx, cancel := context.WithTimeout(r.Context(), 10*time.Second)
	defer cancel()
	for name, q := range queries {
		if q == "" {
			results[name] = map[string]any{"columns": []string{}, "rows": [][]any{}}
			continue
		}
		qr, qErr := s.worker.Query(ctx, worker.QueryParams{
			Profile: prof,
			SQL:     q,
			Limits:  worker.QueryLimits{MaxRows: 50},
		})
		if qErr != nil {
			results[name] = map[string]any{"columns": []string{}, "rows": [][]any{}}
			notes[name] = qErr.Error()
			continue
		}
		results[name] = map[string]any{
			"columns": qr.Columns,
			"rows":    qr.Rows,
		}
	}
	writeJSON(w, http.StatusOK, map[string]any{"engine": engine, "sections": results, "notes": notes})
}
