package httpapi

import (
	"fmt"
	"net/http"
	"strconv"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

const maxLOBChunkBytes = 512 * 1024 // 512 KiB per streaming cursor page

func quoteIdentSimple(driver, ident string) string {
	clean := strings.TrimSpace(ident)
	d := strings.ToLower(driver)
	if strings.Contains(d, "mysql") || strings.Contains(d, "mariadb") || strings.Contains(d, "tidb") {
		return "`" + strings.ReplaceAll(clean, "`", "``") + "`"
	}
	if strings.Contains(d, "sqlserver") || strings.Contains(d, "mssql") {
		return "[" + strings.ReplaceAll(clean, "]", "]]") + "]"
	}
	return `"` + strings.ReplaceAll(clean, `"`, `""`) + `"`
}

func formatScalarLiteral(v any) string {
	if v == nil {
		return "NULL"
	}
	switch x := v.(type) {
	case float64:
		if x == float64(int64(x)) {
			return strconv.FormatInt(int64(x), 10)
		}
		return strconv.FormatFloat(x, 'f', -1, 64)
	case int64:
		return strconv.FormatInt(x, 10)
	case int:
		return strconv.Itoa(x)
	case bool:
		if x {
			return "TRUE"
		}
		return "FALSE"
	default:
		s := strings.ReplaceAll(fmt.Sprintf("%v", v), `'`, `''`)
		return `'` + s + `'`
	}
}

func buildLOBChunkSQL(driver, qualifiedTable, colIdent, whereClause string, offset, chunkBytes int) string {
	d := strings.ToLower(driver)
	oneBased := offset + 1
	switch {
	case strings.Contains(d, "postgres") || strings.Contains(d, "kingbase") || strings.Contains(d, "opengauss"):
		return fmt.Sprintf("SELECT OCTET_LENGTH(CAST(%s AS TEXT)) AS total_len, SUBSTRING(CAST(%s AS TEXT) FROM %d FOR %d) AS chunk_val FROM %s WHERE %s LIMIT 1",
			colIdent, colIdent, oneBased, chunkBytes, qualifiedTable, whereClause)
	case strings.Contains(d, "mysql") || strings.Contains(d, "mariadb") || strings.Contains(d, "tidb"):
		return fmt.Sprintf("SELECT CHAR_LENGTH(%s) AS total_len, SUBSTRING(%s, %d, %d) AS chunk_val FROM %s WHERE %s LIMIT 1",
			colIdent, colIdent, oneBased, chunkBytes, qualifiedTable, whereClause)
	case strings.Contains(d, "oracle") || strings.Contains(d, "dm") || strings.Contains(d, "yashan"):
		return fmt.Sprintf("SELECT LENGTH(%s) AS total_len, SUBSTR(%s, %d, %d) AS chunk_val FROM %s WHERE %s AND ROWNUM = 1",
			colIdent, colIdent, oneBased, chunkBytes, qualifiedTable, whereClause)
	case strings.Contains(d, "sqlserver") || strings.Contains(d, "mssql"):
		return fmt.Sprintf("SELECT TOP 1 LEN(CAST(%s AS NVARCHAR(MAX))) AS total_len, SUBSTRING(CAST(%s AS NVARCHAR(MAX)), %d, %d) AS chunk_val FROM %s WHERE %s",
			colIdent, colIdent, oneBased, chunkBytes, qualifiedTable, whereClause)
	default: // sqlite / duckdb
		return fmt.Sprintf("SELECT LENGTH(CAST(%s AS TEXT)) AS total_len, SUBSTR(CAST(%s AS TEXT), %d, %d) AS chunk_val FROM %s WHERE %s LIMIT 1",
			colIdent, colIdent, oneBased, chunkBytes, qualifiedTable, whereClause)
	}
}

func (s *Server) handleWorkbenchLOBChunk(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req struct {
		Database   string         `json:"database"`
		Schema     string         `json:"schema"`
		Table      string         `json:"table"`
		Column     string         `json:"column"`
		PKValues   map[string]any `json:"pkValues"`
		Offset     int            `json:"offset"`
		ChunkBytes int            `json:"chunkBytes"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.Table) == "" || strings.TrimSpace(req.Column) == "" || len(req.PKValues) == 0 {
		writeError(w, http.StatusBadRequest, "missing_locator", "请提供表名、字段名及主键定位值以读取大字段游标分块")
		return
	}
	if req.Offset < 0 {
		req.Offset = 0
	}
	if req.ChunkBytes <= 0 || req.ChunkBytes > maxLOBChunkBytes {
		req.ChunkBytes = 65536
	}

	asset, ok := s.loadAuthorizedAssetScope(w, r, r.PathValue("assetId"), req.Database, req.Schema, req.Table)
	if !ok {
		return
	}
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "profile_error", err.Error())
		return
	}

	qualifiedTable := quoteIdentSimple(asset.DriverKey, req.Table)
	if strings.TrimSpace(req.Schema) != "" {
		qualifiedTable = quoteIdentSimple(asset.DriverKey, req.Schema) + "." + qualifiedTable
	}
	colIdent := quoteIdentSimple(asset.DriverKey, req.Column)

	var preds []string
	for k, v := range req.PKValues {
		if strings.TrimSpace(k) == "" {
			continue
		}
		if v == nil {
			preds = append(preds, quoteIdentSimple(asset.DriverKey, k)+" IS NULL")
		} else {
			preds = append(preds, quoteIdentSimple(asset.DriverKey, k)+" = "+formatScalarLiteral(v))
		}
	}
	if len(preds) == 0 {
		writeError(w, http.StatusBadRequest, "missing_pk", "缺少有效的主键条件")
		return
	}
	sqlText := buildLOBChunkSQL(asset.DriverKey, qualifiedTable, colIdent, strings.Join(preds, " AND "), req.Offset, req.ChunkBytes)

	spanCtx, endSpan := s.tracer.StartSpan(r.Context(), "worker", "worker.lob_chunk", map[string]string{
		"assetId": asset.ID,
		"table":   req.Table,
	})
	qRes, qErr := s.worker.Query(spanCtx, worker.QueryParams{
		RequestID:    db.NewUUIDv7(),
		TenantUserID: actor.User.ID,
		Profile:      prof,
		Database:     firstString(req.Database, asset.DBName),
		Schema:       req.Schema,
		SQL:          sqlText,
		Limits: worker.QueryLimits{
			MaxRows:      1,
			MaxBytes:     maxLOBChunkBytes + 65536,
			MaxCellBytes: maxLOBChunkBytes + 65536,
		},
	})
	if qErr != nil {
		endSpan("error", qErr.Error())
		writeError(w, http.StatusBadGateway, "worker_error", enrichWorkerError(asset, qErr))
		return
	}
	endSpan("ok", "")

	var totalLen int64
	var chunkStr string
	if len(qRes.Rows) > 0 && len(qRes.Rows[0]) >= 2 {
		switch v := qRes.Rows[0][0].(type) {
		case float64:
			totalLen = int64(v)
		case int64:
			totalLen = v
		case int:
			totalLen = int64(v)
		case string:
			totalLen, _ = strconv.ParseInt(v, 10, 64)
		}
		if qRes.Rows[0][1] != nil {
			chunkStr = fmt.Sprintf("%v", qRes.Rows[0][1])
		}
	}
	readLen := len(chunkStr)
	nextOffset := req.Offset + readLen
	hasMore := int64(nextOffset) < totalLen && readLen > 0

	writeJSON(w, http.StatusOK, map[string]any{
		"totalBytes": totalLen,
		"offset":     req.Offset,
		"chunkBytes": readLen,
		"hasMore":    hasMore,
		"nextOffset": nextOffset,
		"encoding":   "utf-8",
		"data":       chunkStr,
	})
}
