package httpapi

import (
	"context"
	"fmt"
	"hash/fnv"
	"math"
	"net/http"
	"regexp"
	"sort"
	"strconv"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

// SlowSQLFingerprint represents a normalized SQL digest aggregated across executions.
type SlowSQLFingerprint struct {
	Digest           string  `json:"digest"`
	Fingerprint      string  `json:"fingerprint"`
	SampleSQL        string  `json:"sampleSql"`
	ExecCount        int64   `json:"execCount"`
	TotalTimeMs      float64 `json:"totalTimeMs"`
	AvgTimeMs        float64 `json:"avgTimeMs"`
	MaxTimeMs        float64 `json:"maxTimeMs"`
	RowsExamined     int64   `json:"rowsExamined"`
	TotalTimePct     float64 `json:"totalTimePct"`
	OptimizationHint string  `json:"optimizationHint"`
}

// TableStorageStatItem captures table/index sizes and estimated bloat for one table.
type TableStorageStatItem struct {
	Schema      string  `json:"schema"`
	Table       string  `json:"table"`
	RowEstimate int64   `json:"rowEstimate"`
	DataBytes   int64   `json:"dataBytes"`
	IndexBytes  int64   `json:"indexBytes"`
	TotalBytes  int64   `json:"totalBytes"`
	DeadTuples  int64   `json:"deadTuples"`
	BloatPct    float64 `json:"bloatPct"`
}

// TableStorageStatsSummary aggregates instance/schema-level storage metrics.
type TableStorageStatsSummary struct {
	TotalTables     int   `json:"totalTables"`
	TotalBytes      int64 `json:"totalBytes"`
	TotalDataBytes  int64 `json:"totalDataBytes"`
	TotalIndexBytes int64 `json:"totalIndexBytes"`
	HighBloatCount  int   `json:"highBloatCount"`
}

var (
	fpLineCommentRe  = regexp.MustCompile(`--[^\n]*`)
	fpBlockCommentRe = regexp.MustCompile(`(?s)/\*.*?\*/`)
	fpSingleQuoteRe  = regexp.MustCompile(`'(?:[^'\\]|\\.|'')*'`)
	fpDoubleQuoteRe  = regexp.MustCompile(`"(?:[^"\\]|\\.)*"`)
	fpNumberRe       = regexp.MustCompile(`\b\d+(?:\.\d+)?\b`)
	fpInListRe       = regexp.MustCompile(`(?i)\bIN\s*\(\s*(?:\?|\'\?\')(?:\s*,\s*(?:\?|\'\?\'))*\s*\)`)
	fpWhitespaceRe   = regexp.MustCompile(`\s+`)
)

func normalizeSQLFingerprint(raw string) (fingerprint string, digest string) {
	cleaned := fpBlockCommentRe.ReplaceAllString(raw, " ")
	cleaned = fpLineCommentRe.ReplaceAllString(cleaned, " ")
	cleaned = fpSingleQuoteRe.ReplaceAllString(cleaned, "'?'")
	_ = fpDoubleQuoteRe // preserve double-quoted identifiers
	cleaned = fpNumberRe.ReplaceAllString(cleaned, "?")
	cleaned = fpInListRe.ReplaceAllString(cleaned, "IN (?...)")
	cleaned = strings.TrimSpace(fpWhitespaceRe.ReplaceAllString(cleaned, " "))
	if cleaned == "" {
		cleaned = strings.TrimSpace(raw)
	}
	h := fnv.New64a()
	_, _ = h.Write([]byte(strings.ToUpper(cleaned)))
	return cleaned, fmt.Sprintf("%016x", h.Sum64())
}

func inferFingerprintHint(sampleSQL string, avgTimeMs float64, rowsExamined int64) string {
	up := strings.ToUpper(sampleSQL)
	switch {
	case strings.Contains(up, "SELECT *"):
		return "避免 SELECT * 全列扫描，建议显式指定所需字段以触发覆盖索引"
	case strings.Contains(up, "LIKE '%") || strings.Contains(up, "LIKE \"%"):
		return "存在前导通配符 LIKE '%...'，无法走常规 B-Tree 索引，建议改写前缀匹配或启用全文/倒排索引"
	case strings.Contains(up, "SELECT ") && !strings.Contains(up, " WHERE ") && !strings.Contains(up, " LIMIT ") && !strings.Contains(up, " TOP "):
		return "缺少 WHERE 条件或分页上限，建议补充过滤索引列及 LIMIT"
	case rowsExamined >= 50000:
		return fmt.Sprintf("单次扫描约 %d 行数据，建议针对 WHERE / JOIN / ORDER BY 组合条件建立联合索引", rowsExamined)
	case avgTimeMs >= 1000:
		return fmt.Sprintf("平均耗时 %.1f ms，建议使用 EXPLAIN 分析是否存在 Seq Scan 或临时排序", avgTimeMs)
	default:
		return "建议结合 EXPLAIN 检查执行计划与热点索引命中率"
	}
}

func aggregateSlowSQLFingerprints(entries []worker.SlowSQLEntry) []SlowSQLFingerprint {
	type acc struct {
		fp          SlowSQLFingerprint
		weightedSum float64
	}
	byDigest := make(map[string]*acc)
	var grandTotalTime float64
	for _, e := range entries {
		sqlText := strings.TrimSpace(e.SQLDigest)
		if sqlText == "" {
			continue
		}
		fpText, digest := normalizeSQLFingerprint(sqlText)
		count := e.ExecCount
		if count <= 0 {
			count = 1
		}
		totalMs := e.TotalTimeMs
		if totalMs <= 0 && e.MaxTimeMs > 0 {
			totalMs = e.MaxTimeMs
		}
		grandTotalTime += totalMs

		item, exists := byDigest[digest]
		if !exists {
			item = &acc{
				fp: SlowSQLFingerprint{
					Digest:       digest,
					Fingerprint:  fpText,
					SampleSQL:    sqlText,
					MaxTimeMs:    e.MaxTimeMs,
					RowsExamined: e.RowsExamined,
				},
			}
			byDigest[digest] = item
		}
		item.fp.ExecCount += count
		item.fp.TotalTimeMs += totalMs
		item.weightedSum += totalMs
		if e.MaxTimeMs > item.fp.MaxTimeMs {
			item.fp.MaxTimeMs = e.MaxTimeMs
			item.fp.SampleSQL = sqlText
		}
		if e.RowsExamined > item.fp.RowsExamined {
			item.fp.RowsExamined = e.RowsExamined
		}
	}

	out := make([]SlowSQLFingerprint, 0, len(byDigest))
	for _, a := range byDigest {
		if a.fp.ExecCount > 0 {
			a.fp.AvgTimeMs = math.Round((a.fp.TotalTimeMs/float64(a.fp.ExecCount))*100) / 100
		}
		a.fp.TotalTimeMs = math.Round(a.fp.TotalTimeMs*100) / 100
		a.fp.MaxTimeMs = math.Round(a.fp.MaxTimeMs*100) / 100
		if grandTotalTime > 0 {
			a.fp.TotalTimePct = math.Round((a.weightedSum/grandTotalTime)*1000) / 10
		}
		a.fp.OptimizationHint = inferFingerprintHint(a.fp.SampleSQL, a.fp.AvgTimeMs, a.fp.RowsExamined)
		out = append(out, a.fp)
	}
	sort.Slice(out, func(i, j int) bool {
		if out[i].TotalTimeMs != out[j].TotalTimeMs {
			return out[i].TotalTimeMs > out[j].TotalTimeMs
		}
		return out[i].ExecCount > out[j].ExecCount
	})
	return out
}

func (s *Server) handleSlowSQLFingerprints(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	limit, _ := parseLimitOffset(r, 100)
	res, err := s.inspection.SlowSQL(r.Context(), asset.ID, p.User.ID, limit)
	if err != nil {
		writeError(w, http.StatusBadGateway, "slow_sql_failed", err.Error())
		return
	}
	fingerprints := aggregateSlowSQLFingerprints(res.Entries)
	var totalTime float64
	for _, f := range fingerprints {
		totalTime += f.TotalTimeMs
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"assetId":     asset.ID,
		"totalTimeMs": math.Round(totalTime*100) / 100,
		"items":       fingerprints,
	})
}

func sanitizeSQLLiteral(v string) string {
	return strings.ReplaceAll(strings.TrimSpace(v), "'", "''")
}

func buildStorageStatsSQL(driverKey, schema string, limit int) (string, bool) {
	if limit <= 0 || limit > 200 {
		limit = 30
	}
	drv := strings.ToLower(strings.TrimSpace(driverKey))
	cleanSchema := sanitizeSQLLiteral(schema)

	switch drv {
	case "postgresql", "opengauss", "kingbase", "gaussdb":
		filter := "s.schemaname NOT IN ('pg_catalog', 'information_schema')"
		if cleanSchema != "" {
			filter = fmt.Sprintf("s.schemaname = '%s'", cleanSchema)
		}
		return fmt.Sprintf(`SELECT
  s.schemaname AS schema_name,
  s.relname AS table_name,
  COALESCE(s.n_live_tup, 0) AS row_estimate,
  COALESCE(pg_relation_size(s.relid), 0) AS data_bytes,
  COALESCE(pg_indexes_size(s.relid), 0) AS index_bytes,
  COALESCE(pg_total_relation_size(s.relid), 0) AS total_bytes,
  COALESCE(s.n_dead_tup, 0) AS dead_tuples,
  CASE WHEN COALESCE(s.n_live_tup, 0) + COALESCE(s.n_dead_tup, 0) > 0
       THEN ROUND((COALESCE(s.n_dead_tup, 0)::numeric * 100.0) / (s.n_live_tup + s.n_dead_tup), 2)
       ELSE 0 END AS bloat_pct
FROM pg_stat_user_tables s
WHERE %s
ORDER BY total_bytes DESC
LIMIT %d`, filter, limit), true

	case "mysql", "mariadb", "tidb", "oceanbase", "starrocks", "doris":
		filter := "t.table_schema NOT IN ('mysql', 'information_schema', 'performance_schema', 'sys')"
		if cleanSchema != "" {
			filter = fmt.Sprintf("t.table_schema = '%s'", cleanSchema)
		}
		return fmt.Sprintf(`SELECT
  t.table_schema AS schema_name,
  t.table_name AS table_name,
  COALESCE(t.table_rows, 0) AS row_estimate,
  COALESCE(t.data_length, 0) AS data_bytes,
  COALESCE(t.index_length, 0) AS index_bytes,
  COALESCE(t.data_length, 0) + COALESCE(t.index_length, 0) AS total_bytes,
  COALESCE(t.data_free, 0) AS dead_tuples,
  CASE WHEN COALESCE(t.data_length, 0) + COALESCE(t.index_length, 0) > 0
       THEN ROUND((COALESCE(t.data_free, 0) * 100.0) / (COALESCE(t.data_length, 0) + COALESCE(t.index_length, 0)), 2)
       ELSE 0 END AS bloat_pct
FROM information_schema.tables t
WHERE t.table_type = 'BASE TABLE' AND %s
ORDER BY total_bytes DESC
LIMIT %d`, filter, limit), true

	case "dameng", "oracle":
		filter := "OWNER NOT IN ('SYS', 'SYSDBA', 'SYSSSO', 'SYSAUDITOR', 'SYSTEM', 'MDSYS', 'CTXSYS', 'XDB')"
		if cleanSchema != "" {
			filter = fmt.Sprintf("UPPER(OWNER) = UPPER('%s')", cleanSchema)
		}
		return fmt.Sprintf(`SELECT * FROM (
  SELECT
    t.OWNER AS schema_name,
    t.TABLE_NAME AS table_name,
    COALESCE(t.NUM_ROWS, 0) AS row_estimate,
    COALESCE(s.BYTES, 0) AS data_bytes,
    0 AS index_bytes,
    COALESCE(s.BYTES, 0) AS total_bytes,
    0 AS dead_tuples,
    0 AS bloat_pct
  FROM ALL_TABLES t
  LEFT JOIN ALL_SEGMENTS s
    ON s.OWNER = t.OWNER AND s.SEGMENT_NAME = t.TABLE_NAME AND s.SEGMENT_TYPE LIKE 'TABLE%%'
  WHERE %s
  ORDER BY total_bytes DESC
) WHERE ROWNUM <= %d`, filter, limit), true

	case "sqlserver", "mssql":
		filter := "s.name NOT IN ('sys', 'INFORMATION_SCHEMA')"
		if cleanSchema != "" {
			filter = fmt.Sprintf("s.name = '%s'", cleanSchema)
		}
		return fmt.Sprintf(`SELECT TOP %d
  s.name AS schema_name,
  t.name AS table_name,
  SUM(p.rows) AS row_estimate,
  SUM(a.data_pages) * 8192 AS data_bytes,
  (SUM(a.used_pages) - SUM(a.data_pages)) * 8192 AS index_bytes,
  SUM(a.total_pages) * 8192 AS total_bytes,
  (SUM(a.total_pages) - SUM(a.used_pages)) * 8192 AS dead_tuples,
  CASE WHEN SUM(a.total_pages) > 0
       THEN CAST(((SUM(a.total_pages) - SUM(a.used_pages)) * 100.0) / SUM(a.total_pages) AS DECIMAL(10,2))
       ELSE 0 END AS bloat_pct
FROM sys.tables t
JOIN sys.schemas s ON t.schema_id = s.schema_id
JOIN sys.indexes i ON t.object_id = i.object_id
JOIN sys.partitions p ON i.object_id = p.object_id AND i.index_id = p.index_id
JOIN sys.allocation_units a ON p.partition_id = a.container_id
WHERE t.is_ms_shipped = 0 AND %s
GROUP BY s.name, t.name
ORDER BY total_bytes DESC`, limit, filter), true

	case "clickhouse":
		filter := "database NOT IN ('system', 'information_schema', 'INFORMATION_SCHEMA')"
		if cleanSchema != "" {
			filter = fmt.Sprintf("database = '%s'", cleanSchema)
		}
		return fmt.Sprintf(`SELECT
  database AS schema_name,
  table AS table_name,
  sum(rows) AS row_estimate,
  sum(data_compressed_bytes) AS data_bytes,
  sum(primary_key_bytes_in_memory) AS index_bytes,
  sum(bytes_on_disk) AS total_bytes,
  0 AS dead_tuples,
  0 AS bloat_pct
FROM system.parts
WHERE active = 1 AND %s
GROUP BY database, table
ORDER BY total_bytes DESC
LIMIT %d`, filter, limit), true

	case "sqlite", "sqlite3":
		return fmt.Sprintf(`SELECT
  'main' AS schema_name,
  name AS table_name,
  0 AS row_estimate,
  0 AS data_bytes,
  0 AS index_bytes,
  0 AS total_bytes,
  0 AS dead_tuples,
  0 AS bloat_pct
FROM sqlite_master
WHERE type = 'table' AND name NOT LIKE 'sqlite_%%'
ORDER BY name ASC
LIMIT %d`, limit), true

	default:
		return "", false
	}
}

func toInt64Val(v any) int64 {
	switch t := v.(type) {
	case nil:
		return 0
	case int:
		return int64(t)
	case int64:
		return t
	case float64:
		return int64(t)
	case string:
		s := strings.TrimSpace(t)
		if s == "" {
			return 0
		}
		if iv, err := strconv.ParseInt(s, 10, 64); err == nil {
			return iv
		}
		if fv, err := strconv.ParseFloat(s, 64); err == nil {
			return int64(fv)
		}
		return 0
	default:
		return 0
	}
}

func toFloat64Val(v any) float64 {
	switch t := v.(type) {
	case nil:
		return 0
	case float64:
		return t
	case int:
		return float64(t)
	case int64:
		return float64(t)
	case string:
		fv, err := strconv.ParseFloat(strings.TrimSpace(t), 64)
		if err != nil {
			return 0
		}
		return fv
	default:
		return 0
	}
}

func (s *Server) handleTableStorageStats(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	database := strings.TrimSpace(r.URL.Query().Get("database"))
	schema := strings.TrimSpace(r.URL.Query().Get("schema"))
	limit, _ := parseLimitOffset(r, 30)

	asset, ok := s.loadAuthorizedAssetScope(w, r, r.PathValue("assetId"), database, schema, "")
	if !ok {
		return
	}
	dbName := firstString(database, asset.DBName)

	sqlText, supported := buildStorageStatsSQL(asset.DriverKey, schema, limit)
	if !supported {
		writeJSON(w, http.StatusOK, map[string]any{
			"assetId":   asset.ID,
			"driverKey": asset.DriverKey,
			"supported": false,
			"note":      fmt.Sprintf("当前引擎 (%s) 暂不支持表体积与膨胀率目录统计", asset.DriverKey),
			"summary":   TableStorageStatsSummary{},
			"items":     []TableStorageStatItem{},
		})
		return
	}

	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeJSON(w, http.StatusOK, map[string]any{
			"assetId":   asset.ID,
			"driverKey": asset.DriverKey,
			"supported": false,
			"note":      "无法构建实例连接配置：" + err.Error(),
			"summary":   TableStorageStatsSummary{},
			"items":     []TableStorageStatItem{},
		})
		return
	}
	if dbName != "" {
		prof.Database = dbName
	}
	prof.ReadOnly = true

	qCtx, cancel := context.WithTimeout(r.Context(), 10*time.Second)
	defer cancel()
	qRes, err := s.worker.Query(qCtx, worker.QueryParams{
		RequestID:    db.NewUUIDv7(),
		TenantUserID: p.User.ID,
		Profile:      prof,
		Database:     dbName,
		SQL:          sqlText,
		Limits: worker.QueryLimits{
			MaxRows: limit,
		},
	})
	if err != nil {
		writeJSON(w, http.StatusOK, map[string]any{
			"assetId":   asset.ID,
			"driverKey": asset.DriverKey,
			"supported": false,
			"note":      "目录体积查询受限或实例暂不可用：" + err.Error(),
			"summary":   TableStorageStatsSummary{},
			"items":     []TableStorageStatItem{},
		})
		return
	}

	rows := qRes.Rows
	if len(rows) == 0 && len(qRes.ResultSets) > 0 {
		rows = qRes.ResultSets[len(qRes.ResultSets)-1].Rows
	}

	items := make([]TableStorageStatItem, 0, len(rows))
	var summary TableStorageStatsSummary
	for _, row := range rows {
		if len(row) < 8 {
			continue
		}
		rowSchema := strings.TrimSpace(fmt.Sprint(row[0]))
		rowTable := strings.TrimSpace(fmt.Sprint(row[1]))
		if rowTable == "" || rowTable == "<nil>" {
			continue
		}
		// Enforce fine-grained schema/table RBAC check per row.
		if allowed, _ := s.rbac.CanAccessAssetScope(r.Context(), p, asset, dbName, rowSchema, rowTable); !allowed {
			continue
		}
		item := TableStorageStatItem{
			Schema:      rowSchema,
			Table:       rowTable,
			RowEstimate: toInt64Val(row[2]),
			DataBytes:   toInt64Val(row[3]),
			IndexBytes:  toInt64Val(row[4]),
			TotalBytes:  toInt64Val(row[5]),
			DeadTuples:  toInt64Val(row[6]),
			BloatPct:    math.Round(toFloat64Val(row[7])*100) / 100,
		}
		summary.TotalTables++
		summary.TotalBytes += item.TotalBytes
		summary.TotalDataBytes += item.DataBytes
		summary.TotalIndexBytes += item.IndexBytes
		if item.BloatPct >= 20 {
			summary.HighBloatCount++
		}
		items = append(items, item)
	}

	writeJSON(w, http.StatusOK, map[string]any{
		"assetId":   asset.ID,
		"driverKey": asset.DriverKey,
		"supported": true,
		"note":      "",
		"summary":   summary,
		"items":     items,
	})
}
