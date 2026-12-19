package httpapi

import (
	"context"
	"database/sql"
	"fmt"
	"net/http"
	"regexp"
	"strings"
	"time"

	_ "modernc.org/sqlite"
)

func (s *Server) registerFileAnalyticsRoutes(mux *http.ServeMux) {
	mux.HandleFunc("POST /api/v1/workbench/file-analytics/query", s.rbac.Middleware("query:read", s.handleFileAnalyticsQuery))
}

type fileAnalyticsTable struct {
	Name    string  `json:"name"`
	Columns []string `json:"columns"`
	Rows    [][]any `json:"rows"`
}

var (
	fileAnalyticsIdentRe     = regexp.MustCompile(`^[A-Za-z_][A-Za-z0-9_]*$`)
	fileAnalyticsForbiddenRe = regexp.MustCompile(`(?i)\b(INSERT|UPDATE|DELETE|DROP|ALTER|CREATE|REPLACE|TRUNCATE|ATTACH|DETACH|PRAGMA|VACUUM|REINDEX|BEGIN|COMMIT|ROLLBACK)\b`)
)

func quoteSQLiteIdent(name string) string {
	return `"` + strings.ReplaceAll(name, `"`, `""`) + `"`
}

func sanitizeLocalTableName(raw string, fallback string) string {
	s := strings.TrimSpace(raw)
	if s == "" {
		return fallback
	}
	var b strings.Builder
	for i, r := range s {
		isLetter := (r >= 'a' && r <= 'z') || (r >= 'A' && r <= 'Z') || r == '_'
		isDigit := r >= '0' && r <= '9'
		if isLetter || (isDigit && i > 0) {
			b.WriteRune(r)
		} else {
			b.WriteByte('_')
		}
	}
	out := b.String()
	if out == "" || !fileAnalyticsIdentRe.MatchString(out) {
		return fallback
	}
	return out
}

func stripSQLCommentsPrefix(s string) string {
	out := strings.TrimSpace(s)
	for {
		if strings.HasPrefix(out, "--") {
			if idx := strings.IndexByte(out, '\n'); idx >= 0 {
				out = strings.TrimSpace(out[idx+1:])
				continue
			}
			return ""
		}
		if strings.HasPrefix(out, "/*") {
			if idx := strings.Index(out, "*/"); idx >= 0 {
				out = strings.TrimSpace(out[idx+2:])
				continue
			}
			return ""
		}
		break
	}
	return out
}

func validateReadOnlyAnalyticsSQL(query string) error {
	trimmed := stripSQLCommentsPrefix(query)
	if trimmed == "" {
		return fmt.Errorf("SQL 不能为空")
	}
	upper := strings.ToUpper(trimmed)
	if !strings.HasPrefix(upper, "SELECT") && !strings.HasPrefix(upper, "WITH") && !strings.HasPrefix(upper, "EXPLAIN") {
		return fmt.Errorf("仅支持只读 SELECT / WITH / EXPLAIN 查询")
	}
	// Strip single-quoted string literals before checking forbidden keywords
	cleaned := regexp.MustCompile(`'([^']|'')*'`).ReplaceAllString(trimmed, "''")
	if fileAnalyticsForbiddenRe.MatchString(cleaned) {
		return fmt.Errorf("本地文件分析沙箱禁止执行写操作或 PRAGMA/ATTACH 语句")
	}
	return nil
}

func inferSQLiteColumnType(rows [][]any, colIdx int) string {
	hasFloat := false
	hasInt := false
	hasText := false
	limit := len(rows)
	if limit > 100 {
		limit = 100
	}
	for i := 0; i < limit; i++ {
		if colIdx >= len(rows[i]) || rows[i][colIdx] == nil {
			continue
		}
		switch v := rows[i][colIdx].(type) {
		case bool:
			hasInt = true
		case float64:
			if v == float64(int64(v)) {
				hasInt = true
			} else {
				hasFloat = true
			}
		case string:
			if strings.TrimSpace(v) != "" {
				hasText = true
			}
		default:
			hasText = true
		}
	}
	if hasText {
		return "TEXT"
	}
	if hasFloat {
		return "REAL"
	}
	if hasInt {
		return "INTEGER"
	}
	return "TEXT"
}

func (s *Server) handleFileAnalyticsQuery(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Tables  []fileAnalyticsTable `json:"tables"`
		SQL     string               `json:"sql"`
		MaxRows int                  `json:"maxRows"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if len(req.Tables) == 0 {
		writeError(w, http.StatusBadRequest, "bad_request", "请至少导入一个本地数据表")
		return
	}
	if len(req.Tables) > 5 {
		writeError(w, http.StatusBadRequest, "too_many_tables", "单次分析最多支持 5 个本地文件表")
		return
	}
	if err := validateReadOnlyAnalyticsSQL(req.SQL); err != nil {
		writeError(w, http.StatusBadRequest, "readonly_violation", err.Error())
		return
	}
	maxRows := req.MaxRows
	if maxRows <= 0 {
		maxRows = 500
	}
	if maxRows > 500 {
		maxRows = 500
	}

	totalRows := 0
	for _, t := range req.Tables {
		if len(t.Columns) == 0 || len(t.Columns) > 100 {
			writeError(w, http.StatusBadRequest, "bad_schema", "每个本地表列数须在 1 到 100 之间")
			return
		}
		totalRows += len(t.Rows)
		if totalRows > 10000 {
			writeError(w, http.StatusBadRequest, "too_many_rows", "单次分析总行数不能超过 10,000 行")
			return
		}
	}

	start := time.Now()
	memDB, err := sql.Open("sqlite", ":memory:")
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sqlite_open_failed", err.Error())
		return
	}
	defer memDB.Close()
	memDB.SetMaxOpenConns(1)

	ctx, cancel := context.WithTimeout(r.Context(), 10*time.Second)
	defer cancel()

	usedNames := map[string]bool{}
	for tIdx, tbl := range req.Tables {
		tName := sanitizeLocalTableName(tbl.Name, fmt.Sprintf("t%d", tIdx+1))
		if usedNames[strings.ToLower(tName)] {
			tName = fmt.Sprintf("%s_%d", tName, tIdx+1)
		}
		usedNames[strings.ToLower(tName)] = true

		colDefs := make([]string, len(tbl.Columns))
		placeholders := make([]string, len(tbl.Columns))
		usedCols := map[string]int{}
		for cIdx, rawCol := range tbl.Columns {
			cName := strings.TrimSpace(rawCol)
			if cName == "" {
				cName = fmt.Sprintf("col_%d", cIdx+1)
			}
			low := strings.ToLower(cName)
			if cnt := usedCols[low]; cnt > 0 {
				cName = fmt.Sprintf("%s_%d", cName, cnt+1)
			}
			usedCols[low]++
			colDefs[cIdx] = fmt.Sprintf("%s %s", quoteSQLiteIdent(cName), inferSQLiteColumnType(tbl.Rows, cIdx))
			placeholders[cIdx] = "?"
		}

		createSQL := fmt.Sprintf("CREATE TABLE %s (%s)", quoteSQLiteIdent(tName), strings.Join(colDefs, ", "))
		if _, err := memDB.ExecContext(ctx, createSQL); err != nil {
			writeError(w, http.StatusBadRequest, "create_table_failed", fmt.Sprintf("创建内存表 %s 失败: %v", tName, err))
			return
		}

		if len(tbl.Rows) > 0 {
			tx, err := memDB.BeginTx(ctx, nil)
			if err != nil {
				writeError(w, http.StatusInternalServerError, "tx_failed", err.Error())
				return
			}
			insertSQL := fmt.Sprintf("INSERT INTO %s VALUES (%s)", quoteSQLiteIdent(tName), strings.Join(placeholders, ", "))
			stmt, err := tx.PrepareContext(ctx, insertSQL)
			if err != nil {
				_ = tx.Rollback()
				writeError(w, http.StatusInternalServerError, "prepare_failed", err.Error())
				return
			}
			args := make([]any, len(tbl.Columns))
			for _, row := range tbl.Rows {
				for i := range tbl.Columns {
					if i < len(row) {
						switch v := row[i].(type) {
						case bool:
							if v {
								args[i] = int64(1)
							} else {
								args[i] = int64(0)
							}
						default:
							args[i] = v
						}
					} else {
						args[i] = nil
					}
				}
				if _, err := stmt.ExecContext(ctx, args...); err != nil {
					_ = stmt.Close()
					_ = tx.Rollback()
					writeError(w, http.StatusBadRequest, "insert_failed", err.Error())
					return
				}
			}
			_ = stmt.Close()
			if err := tx.Commit(); err != nil {
				writeError(w, http.StatusInternalServerError, "commit_failed", err.Error())
				return
			}
		}
	}

	if _, err := memDB.ExecContext(ctx, "PRAGMA query_only = ON"); err != nil {
		writeError(w, http.StatusInternalServerError, "pragma_failed", err.Error())
		return
	}

	rows, err := memDB.QueryContext(ctx, req.SQL)
	if err != nil {
		writeError(w, http.StatusBadRequest, "query_failed", err.Error())
		return
	}
	defer rows.Close()

	cols, err := rows.Columns()
	if err != nil {
		writeError(w, http.StatusInternalServerError, "columns_failed", err.Error())
		return
	}
	outRows := make([][]any, 0, 64)
	truncated := false
	for rows.Next() {
		if len(outRows) >= maxRows {
			truncated = true
			break
		}
		scanDst := make([]any, len(cols))
		scanPtrs := make([]any, len(cols))
		for i := range scanDst {
			scanPtrs[i] = &scanDst[i]
		}
		if err := rows.Scan(scanPtrs...); err != nil {
			writeError(w, http.StatusInternalServerError, "scan_failed", err.Error())
			return
		}
		for i, v := range scanDst {
			if b, ok := v.([]byte); ok {
				scanDst[i] = string(b)
			}
		}
		outRows = append(outRows, scanDst)
	}
	if err := rows.Err(); err != nil {
		writeError(w, http.StatusBadRequest, "rows_error", err.Error())
		return
	}

	writeJSON(w, http.StatusOK, map[string]any{
		"columns":    cols,
		"rows":       outRows,
		"rowCount":   len(outRows),
		"truncated":  truncated,
		"durationMs": time.Since(start).Milliseconds(),
	})
}
