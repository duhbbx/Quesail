package httpapi

import (
	"archive/zip"
	"bytes"
	"errors"
	"io"
	"net/http"
	"path/filepath"
	"strconv"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

const (
	maxSQLAssessUploadBytes     = 24 << 20 // 24 MiB request cap
	maxSQLAssessFiles           = 100
	maxSQLAssessEntryBytes      = 2 << 20  // 2 MiB per SQL/log file
	maxSQLAssessTotalUnzipBytes = 12 << 20 // 12 MiB unzipped budget
)

func (s *Server) registerMigrationStudioRoutes(mux *http.ServeMux) {
	mux.HandleFunc("POST /api/v1/migration/sql-assess", s.rbac.Middleware("query:read", s.handleMigrationSQLAssess))
	mux.HandleFunc("POST /api/v1/migration/schemas", s.rbac.Middleware("query:read", s.handleMigrationStudioSchemas))
	mux.HandleFunc("POST /api/v1/migration/assess", s.rbac.Middleware("query:read", s.handleMigrationStudioAssess))
	mux.HandleFunc("POST /api/v1/migration/plan", s.rbac.Middleware("query:read", s.handleMigrationStudioPlan))
	mux.HandleFunc("POST /api/v1/migration/execute", s.rbac.Middleware("query:read", s.handleMigrationStudioExecute))
}

func isSupportedSQLInputExt(name string) string {
	ext := strings.ToLower(filepath.Ext(strings.TrimSpace(name)))
	switch ext {
	case ".sql", ".ddl", ".dml", ".txt", ".log", ".slow", ".zip":
		return ext
	default:
		return ""
	}
}

func normalizeAssessInputContent(ext, raw string) string {
	trimmed := strings.TrimSpace(strings.TrimPrefix(raw, "\xef\xbb\xbf"))
	if trimmed == "" {
		return ""
	}
	if ext == ".log" || ext == ".slow" || ext == ".txt" || looksLikeSlowLog(trimmed) {
		extracted := extractSQLFromSlowLog(trimmed)
		if strings.TrimSpace(extracted) != "" {
			return extracted
		}
	}
	return trimmed
}

func looksLikeSlowLog(s string) bool {
	return strings.Contains(s, "# Query_time:") ||
		strings.Contains(s, "# User@Host:") ||
		(strings.Contains(s, "duration:") && strings.Contains(s, "statement:"))
}

// extractSQLFromSlowLog extracts SQL statements from MySQL slow query logs or PostgreSQL log files.
func extractSQLFromSlowLog(content string) string {
	lines := strings.Split(strings.ReplaceAll(content, "\r\n", "\n"), "\n")
	var out []string
	var cur []string
	inSlowBlock := false

	flushCur := func() {
		if len(cur) == 0 {
			return
		}
		stmt := strings.TrimSpace(strings.Join(cur, "\n"))
		cur = nil
		if stmt == "" {
			return
		}
		lower := strings.ToLower(strings.TrimRight(stmt, "; \t\n\r"))
		if strings.HasPrefix(lower, "set timestamp=") || strings.HasPrefix(lower, "use ") {
			return
		}
		if !strings.HasSuffix(stmt, ";") {
			stmt += ";"
		}
		out = append(out, stmt)
	}

	for _, rawLine := range lines {
		line := strings.TrimSpace(rawLine)
		if line == "" {
			if inSlowBlock {
				flushCur()
				inSlowBlock = false
			}
			continue
		}
		// MySQL slow log header lines
		if strings.HasPrefix(line, "# Time:") ||
			strings.HasPrefix(line, "# User@Host:") ||
			strings.HasPrefix(line, "# Thread_id:") ||
			strings.HasPrefix(line, "# Query_time:") ||
			strings.HasPrefix(line, "# Schema:") ||
			strings.HasPrefix(line, "# Bytes_sent:") {
			flushCur()
			inSlowBlock = true
			continue
		}
		if strings.HasPrefix(line, "Time                 Id Command") ||
			strings.HasPrefix(line, "Tcp port:") ||
			strings.HasPrefix(line, "/usr/sbin/mysqld") ||
			strings.HasPrefix(line, "/usr/local/mysql") {
			continue
		}
		// PostgreSQL log line: "... LOG:  duration: 123.45 ms  statement: SELECT ..."
		if idx := strings.Index(rawLine, "statement:"); idx >= 0 {
			prefix := strings.ToLower(rawLine[:idx])
			if strings.Contains(prefix, "duration:") || strings.Contains(prefix, "log:") {
				flushCur()
				stmtPart := strings.TrimSpace(rawLine[idx+len("statement:"):])
				if stmtPart != "" {
					cur = append(cur, stmtPart)
					if strings.HasSuffix(stmtPart, ";") {
						flushCur()
					}
					inSlowBlock = true
				}
				continue
			}
		}
		if idx := strings.Index(rawLine, "execute <"); idx >= 0 {
			if colon := strings.Index(rawLine[idx:], ":"); colon >= 0 {
				prefix := strings.ToLower(rawLine[:idx])
				if strings.Contains(prefix, "duration:") || strings.Contains(prefix, "log:") {
					flushCur()
					stmtPart := strings.TrimSpace(rawLine[idx+colon+1:])
					if stmtPart != "" {
						cur = append(cur, stmtPart)
						flushCur()
						inSlowBlock = true
					}
					continue
				}
			}
		}
		if inSlowBlock {
			if strings.HasPrefix(line, "#") {
				continue
			}
			low := strings.ToLower(line)
			if strings.HasPrefix(low, "set timestamp=") {
				continue
			}
			cur = append(cur, rawLine)
			if strings.HasSuffix(line, ";") {
				flushCur()
			}
			continue
		}
		cur = append(cur, rawLine)
	}
	flushCur()
	if len(out) > 0 {
		return strings.Join(out, "\n")
	}
	return strings.TrimSpace(content)
}

func appendAssessFileItem(items []worker.SQLBatchItemInput, name string, data []byte, unzipBudget *int64) ([]worker.SQLBatchItemInput, error) {
	if len(items) >= maxSQLAssessFiles {
		return items, nil
	}
	cleanName := filepath.ToSlash(strings.TrimSpace(name))
	if cleanName == "" || strings.HasPrefix(cleanName, "__MACOSX/") || strings.HasPrefix(filepath.Base(cleanName), "._") {
		return items, nil
	}
	ext := isSupportedSQLInputExt(cleanName)
	if ext == "" {
		return items, nil
	}
	if ext == ".zip" {
		zr, err := zip.NewReader(bytes.NewReader(data), int64(len(data)))
		if err != nil {
			return nil, errors.New("压缩包解析失败，请确认 ZIP 文件未损坏")
		}
		for _, f := range zr.File {
			if len(items) >= maxSQLAssessFiles {
				break
			}
			if f.FileInfo().IsDir() {
				continue
			}
			entryName := filepath.ToSlash(f.Name)
			if strings.HasPrefix(entryName, "__MACOSX/") || strings.HasPrefix(filepath.Base(entryName), "._") {
				continue
			}
			entryExt := isSupportedSQLInputExt(entryName)
			if entryExt == "" || entryExt == ".zip" {
				continue
			}
			rc, err := f.Open()
			if err != nil {
				continue
			}
			limited := io.LimitReader(rc, maxSQLAssessEntryBytes+1)
			rawBytes, readErr := io.ReadAll(limited)
			_ = rc.Close()
			if readErr != nil || int64(len(rawBytes)) > maxSQLAssessEntryBytes {
				continue
			}
			*unzipBudget += int64(len(rawBytes))
			if *unzipBudget > maxSQLAssessTotalUnzipBytes {
				return nil, errors.New("压缩包解压后文本体积超过 12MB 上限")
			}
			if normalized := normalizeAssessInputContent(entryExt, string(rawBytes)); normalized != "" {
				items = append(items, worker.SQLBatchItemInput{
					FileName: entryName,
					SQL:      normalized,
				})
			}
		}
		return items, nil
	}

	if len(data) > maxSQLAssessEntryBytes {
		data = data[:maxSQLAssessEntryBytes]
	}
	if normalized := normalizeAssessInputContent(ext, string(data)); normalized != "" {
		items = append(items, worker.SQLBatchItemInput{
			FileName: cleanName,
			SQL:      normalized,
		})
	}
	return items, nil
}

func parseBoolFormValue(raw string, defVal bool) bool {
	s := strings.TrimSpace(strings.ToLower(raw))
	if s == "" {
		return defVal
	}
	b, err := strconv.ParseBool(s)
	if err != nil {
		return defVal
	}
	return b
}

func (s *Server) handleMigrationSQLAssess(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	ct := strings.ToLower(strings.TrimSpace(r.Header.Get("Content-Type")))

	var params worker.SQLBatchAssessParams
	if strings.HasPrefix(ct, "multipart/form-data") {
		r.Body = http.MaxBytesReader(w, r.Body, maxSQLAssessUploadBytes)
		if err := r.ParseMultipartForm(maxSQLAssessUploadBytes); err != nil {
			writeError(w, http.StatusBadRequest, "bad_multipart", "解析上传表单失败或文件超过 24MB 上限")
			return
		}
		params.SourceDriver = strings.TrimSpace(r.FormValue("sourceDriver"))
		params.TargetDriver = strings.TrimSpace(r.FormValue("targetDriver"))
		params.Mode = strings.TrimSpace(r.FormValue("mode"))
		params.EnableCanonicalMatrix = parseBoolFormValue(r.FormValue("enableCanonicalMatrix"), true)
		params.TopologicalSchema = parseBoolFormValue(r.FormValue("topologicalSchema"), false)
		params.SourceQualifier = strings.TrimSpace(r.FormValue("sourceQualifier"))
		params.TargetQualifier = strings.TrimSpace(r.FormValue("targetQualifier"))

		var items []worker.SQLBatchItemInput
		var unzipBudget int64
		if rawSQL := strings.TrimSpace(r.FormValue("sql")); rawSQL != "" {
			fileName := firstString(strings.TrimSpace(r.FormValue("fileName")), "pasted.sql")
			normalized := normalizeAssessInputContent(filepath.Ext(fileName), rawSQL)
			if normalized != "" {
				items = append(items, worker.SQLBatchItemInput{FileName: fileName, SQL: normalized})
			}
		}
		for _, field := range []string{"files", "file"} {
			if r.MultipartForm == nil {
				break
			}
			for _, fh := range r.MultipartForm.File[field] {
				f, err := fh.Open()
				if err != nil {
					writeError(w, http.StatusBadRequest, "file_open_failed", "读取上传文件失败")
					return
				}
				rawBytes, readErr := io.ReadAll(io.LimitReader(f, maxSQLAssessUploadBytes+1))
				_ = f.Close()
				if readErr != nil {
					writeError(w, http.StatusBadRequest, "file_read_failed", "读取上传文件内容失败")
					return
				}
				var appendErr error
				items, appendErr = appendAssessFileItem(items, fh.Filename, rawBytes, &unzipBudget)
				if appendErr != nil {
					writeError(w, http.StatusBadRequest, "invalid_archive", appendErr.Error())
					return
				}
			}
		}
		params.Items = items
	} else {
		var req struct {
			SourceDriver          string                     `json:"sourceDriver"`
			TargetDriver          string                     `json:"targetDriver"`
			Mode                  string                     `json:"mode"`
			EnableCanonicalMatrix *bool                      `json:"enableCanonicalMatrix"`
			TopologicalSchema     bool                       `json:"topologicalSchema"`
			SourceQualifier       string                     `json:"sourceQualifier"`
			TargetQualifier       string                     `json:"targetQualifier"`
			FileName              string                     `json:"fileName"`
			SQL                   string                     `json:"sql"`
			Items                 []worker.SQLBatchItemInput `json:"items"`
		}
		if err := decodeJSON(r, &req); err != nil {
			writeError(w, http.StatusBadRequest, "bad_request", err.Error())
			return
		}
		params.SourceDriver = strings.TrimSpace(req.SourceDriver)
		params.TargetDriver = strings.TrimSpace(req.TargetDriver)
		params.Mode = strings.TrimSpace(req.Mode)
		params.EnableCanonicalMatrix = true
		if req.EnableCanonicalMatrix != nil {
			params.EnableCanonicalMatrix = *req.EnableCanonicalMatrix
		}
		params.TopologicalSchema = req.TopologicalSchema
		params.SourceQualifier = strings.TrimSpace(req.SourceQualifier)
		params.TargetQualifier = strings.TrimSpace(req.TargetQualifier)

		for _, it := range req.Items {
			if len(params.Items) >= maxSQLAssessFiles {
				break
			}
			fname := firstString(strings.TrimSpace(it.FileName), "script.sql")
			if normalized := normalizeAssessInputContent(filepath.Ext(fname), it.SQL); normalized != "" {
				params.Items = append(params.Items, worker.SQLBatchItemInput{FileName: fname, SQL: normalized})
			}
		}
		if strings.TrimSpace(req.SQL) != "" {
			fname := firstString(strings.TrimSpace(req.FileName), "pasted.sql")
			if normalized := normalizeAssessInputContent(filepath.Ext(fname), req.SQL); normalized != "" {
				params.Items = append(params.Items, worker.SQLBatchItemInput{FileName: fname, SQL: normalized})
			}
		}
	}

	if params.SourceDriver == "" || params.TargetDriver == "" {
		writeError(w, http.StatusBadRequest, "missing_dialect", "请指定源端与目标端数据库方言")
		return
	}
	if len(params.Items) == 0 {
		writeError(w, http.StatusBadRequest, "empty_sql", "请上传 SQL/慢日志/ZIP 文件或粘贴待评估的 SQL 脚本")
		return
	}

	res, err := s.worker.SQLBatchAssess(r.Context(), params)
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_error", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "migration", "sql_batch_assess", "low", clientIP(r), map[string]any{
		"sourceDriver":    params.SourceDriver,
		"targetDriver":    params.TargetDriver,
		"mode":            res.Mode,
		"totalFiles":      res.TotalFiles,
		"totalStatements": res.TotalStatements,
		"score":           res.CompatibilityScore,
	})
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleMigrationStudioSchemas(w http.ResponseWriter, r *http.Request) {
	var req struct {
		AssetID  string `json:"assetId"`
		Database string `json:"database"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	asset, ok := s.loadAuthorizedAsset(w, r, req.AssetID, req.Database, "")
	if !ok {
		return
	}
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "profile_error", err.Error())
		return
	}
	res, err := s.worker.MigrationSchemas(r.Context(), worker.MigrationSchemasParams{
		Profile:  prof,
		Database: firstString(strings.TrimSpace(req.Database), asset.DBName),
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleMigrationStudioAssess(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req struct {
		SourceAssetID          string   `json:"sourceAssetId"`
		TargetAssetID          string   `json:"targetAssetId"`
		SourceDatabase         string   `json:"sourceDatabase"`
		TargetDatabase         string   `json:"targetDatabase"`
		SourceSchemas          []string `json:"sourceSchemas"`
		TargetSchema           string   `json:"targetSchema"`
		IndexOverheadFactor    float64  `json:"indexOverheadFactor"`
		AutoCreateTargetSchema bool     `json:"autoCreateTargetSchema"`
		CaseSensitive          bool     `json:"caseSensitive"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if len(req.SourceSchemas) == 0 {
		writeError(w, http.StatusBadRequest, "missing_schemas", "请至少选择一个源端 Schema")
		return
	}
	srcAsset, ok := s.loadAuthorizedAsset(w, r, req.SourceAssetID, req.SourceDatabase, "")
	if !ok {
		return
	}
	tgtAsset, ok := s.loadAuthorizedAsset(w, r, req.TargetAssetID, req.TargetDatabase, "")
	if !ok {
		return
	}
	srcProf, err := s.inspection.BuildWorkerProfile(srcAsset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "source_profile_error", err.Error())
		return
	}
	tgtProf, err := s.inspection.BuildWorkerProfile(tgtAsset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "target_profile_error", err.Error())
		return
	}
	if req.IndexOverheadFactor <= 0 {
		req.IndexOverheadFactor = 1.25
	}
	res, err := s.worker.MigrationAssess(r.Context(), worker.MigrationAssessParams{
		SourceProfile:          srcProf,
		TargetProfile:          tgtProf,
		SourceDatabase:         firstString(strings.TrimSpace(req.SourceDatabase), srcAsset.DBName),
		TargetDatabase:         firstString(strings.TrimSpace(req.TargetDatabase), tgtAsset.DBName),
		SourceSchemas:          req.SourceSchemas,
		TargetSchema:           firstString(strings.TrimSpace(req.TargetSchema), "public"),
		IndexOverheadFactor:    req.IndexOverheadFactor,
		AutoCreateTargetSchema: req.AutoCreateTargetSchema,
		CaseSensitive:          req.CaseSensitive,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_error", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, tgtAsset.ID, tgtAsset.EnvTier, "migration", "migration_assess", "low", clientIP(r), map[string]any{
		"sourceAssetId": srcAsset.ID,
		"targetAssetId": tgtAsset.ID,
		"schemas":       req.SourceSchemas,
		"totalObjects":  res.Strategy.TotalObjects,
	})
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleMigrationStudioPlan(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req struct {
		SourceAssetID         string                             `json:"sourceAssetId"`
		TargetAssetID         string                             `json:"targetAssetId"`
		SourceDatabase        string                             `json:"sourceDatabase"`
		TargetDatabase        string                             `json:"targetDatabase"`
		SourceSchemas         []string                           `json:"sourceSchemas"`
		TargetSchema          string                             `json:"targetSchema"`
		ObjectConflict        string                             `json:"objectConflict"`
		DataConflict          string                             `json:"dataConflict"`
		IdentifierCase        string                             `json:"identifierCase"`
		CaseSensitiveMatching     bool                               `json:"caseSensitiveMatching"`
		EmulateSequencesWithTable bool                               `json:"emulateSequencesWithTable"`
		LengthPolicy              worker.MigrationColumnLengthPolicy `json:"lengthPolicy"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if len(req.SourceSchemas) == 0 {
		writeError(w, http.StatusBadRequest, "missing_schemas", "请至少选择一个源端 Schema")
		return
	}
	srcAsset, ok := s.loadAuthorizedAsset(w, r, req.SourceAssetID, req.SourceDatabase, "")
	if !ok {
		return
	}
	tgtAsset, ok := s.loadAuthorizedAsset(w, r, req.TargetAssetID, req.TargetDatabase, "")
	if !ok {
		return
	}
	srcProf, err := s.inspection.BuildWorkerProfile(srcAsset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "source_profile_error", err.Error())
		return
	}
	tgtProf, err := s.inspection.BuildWorkerProfile(tgtAsset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "target_profile_error", err.Error())
		return
	}
	res, err := s.worker.MigrationPlan(r.Context(), worker.MigrationPlanParams{
		SourceProfile:         srcProf,
		TargetProfile:         tgtProf,
		SourceDatabase:        firstString(strings.TrimSpace(req.SourceDatabase), srcAsset.DBName),
		TargetDatabase:        firstString(strings.TrimSpace(req.TargetDatabase), tgtAsset.DBName),
		SourceSchemas:         req.SourceSchemas,
		TargetSchema:          firstString(strings.TrimSpace(req.TargetSchema), "public"),
		ObjectConflict:        firstString(strings.TrimSpace(req.ObjectConflict), "skip"),
		DataConflict:          firstString(strings.TrimSpace(req.DataConflict), "append"),
		IdentifierCase:        firstString(strings.TrimSpace(req.IdentifierCase), "target_default"),
		CaseSensitiveMatching:     req.CaseSensitiveMatching,
		EmulateSequencesWithTable: req.EmulateSequencesWithTable,
		LengthPolicy:              req.LengthPolicy,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_error", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, tgtAsset.ID, tgtAsset.EnvTier, "migration", "migration_plan", "low", clientIP(r), map[string]any{
		"sourceAssetId": srcAsset.ID,
		"targetAssetId": tgtAsset.ID,
		"totalObjects":  res.Summary.TotalObjects,
	})
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleMigrationStudioExecute(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req struct {
		SourceAssetID          string                             `json:"sourceAssetId"`
		TargetAssetID          string                             `json:"targetAssetId"`
		SourceDatabase         string                             `json:"sourceDatabase"`
		TargetDatabase         string                             `json:"targetDatabase"`
		SourceSchemas          []string                           `json:"sourceSchemas"`
		TargetSchema           string                             `json:"targetSchema"`
		ObjectConflict         string                             `json:"objectConflict"`
		DataConflict           string                             `json:"dataConflict"`
		IdentifierCase         string                             `json:"identifierCase"`
		CaseSensitiveMatching     bool                               `json:"caseSensitiveMatching"`
		EmulateSequencesWithTable bool                               `json:"emulateSequencesWithTable"`
		LengthPolicy              worker.MigrationColumnLengthPolicy `json:"lengthPolicy"`
		SelectedObjectKeys     []string                           `json:"selectedObjectKeys"`
		MigrateDataKeys        []string                           `json:"migrateDataKeys"`
		EditedDDLs             map[string]string                  `json:"editedDdls"`
		BatchSize              int                                `json:"batchSize"`
		WorkerThreads          int                                `json:"workerThreads"`
		ContinueOnError        bool                               `json:"continueOnError"`
		SplitTableConstraints  bool                               `json:"splitTableConstraints"`
		AutoCreateTargetSchema bool                               `json:"autoCreateTargetSchema"`
		SampleVerifyRows       int                                `json:"sampleVerifyRows"`
		MaxRowsPerSec          int                                `json:"maxRowsPerSec,omitempty"`
		ResumeFailedOnly       bool                               `json:"resumeFailedOnly,omitempty"`
		DryRun                 bool                               `json:"dryRun"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if len(req.SourceSchemas) == 0 {
		writeError(w, http.StatusBadRequest, "missing_schemas", "请至少选择一个源端 Schema")
		return
	}
	srcAsset, ok := s.loadAuthorizedAsset(w, r, req.SourceAssetID, req.SourceDatabase, "")
	if !ok {
		return
	}
	tgtAsset, ok := s.loadAuthorizedAsset(w, r, req.TargetAssetID, req.TargetDatabase, "")
	if !ok {
		return
	}
	srcProf, err := s.inspection.BuildWorkerProfile(srcAsset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "source_profile_error", err.Error())
		return
	}
	tgtProf, err := s.inspection.BuildWorkerProfile(tgtAsset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "target_profile_error", err.Error())
		return
	}

	dryRunForced := false
	dryRunReason := ""
	if (tgtAsset.EnvTier == "prod" || tgtAsset.ReadOnly) && !req.DryRun {
		req.DryRun = true
		dryRunForced = true
		dryRunReason = "目标库为生产或只读环境，已强制切换为仅生成脚本（Dry-Run），请提交变更审批工单执行"
	}

	batchSize := req.BatchSize
	if batchSize <= 0 {
		batchSize = 500
	} else if batchSize > 5000 {
		batchSize = 5000
	}
	workerThreads := req.WorkerThreads
	if workerThreads <= 0 {
		workerThreads = 2
	} else if workerThreads > 8 {
		workerThreads = 8
	}
	if req.MaxRowsPerSec > 0 {
		// Apply conservative batch & concurrency caps when operator enables throttling.
		if capBatch := req.MaxRowsPerSec / 2; capBatch < batchSize {
			batchSize = capBatch
			if batchSize < 50 {
				batchSize = 50
			}
		}
		if req.MaxRowsPerSec <= 1000 && workerThreads > 1 {
			workerThreads = 1
		} else if req.MaxRowsPerSec <= 3000 && workerThreads > 2 {
			workerThreads = 2
		}
	}
	sampleVerify := req.SampleVerifyRows
	if sampleVerify < 0 {
		sampleVerify = 0
	} else if sampleVerify == 0 {
		sampleVerify = 50
	} else if sampleVerify > 1000 {
		sampleVerify = 1000
	}

	res, err := s.worker.MigrationExecute(r.Context(), worker.MigrationExecuteParams{
		SourceProfile:          srcProf,
		TargetProfile:          tgtProf,
		SourceDatabase:         firstString(strings.TrimSpace(req.SourceDatabase), srcAsset.DBName),
		TargetDatabase:         firstString(strings.TrimSpace(req.TargetDatabase), tgtAsset.DBName),
		SourceSchemas:          req.SourceSchemas,
		TargetSchema:           firstString(strings.TrimSpace(req.TargetSchema), "public"),
		ObjectConflict:         firstString(strings.TrimSpace(req.ObjectConflict), "skip"),
		DataConflict:           firstString(strings.TrimSpace(req.DataConflict), "append"),
		IdentifierCase:         firstString(strings.TrimSpace(req.IdentifierCase), "target_default"),
		CaseSensitiveMatching:     req.CaseSensitiveMatching,
		EmulateSequencesWithTable: req.EmulateSequencesWithTable,
		LengthPolicy:              req.LengthPolicy,
		SelectedObjectKeys:     req.SelectedObjectKeys,
		MigrateDataKeys:        req.MigrateDataKeys,
		EditedDDLs:             req.EditedDDLs,
		BatchSize:              batchSize,
		WorkerThreads:          workerThreads,
		ContinueOnError:        req.ContinueOnError,
		SplitTableConstraints:  req.SplitTableConstraints,
		AutoCreateTargetSchema: req.AutoCreateTargetSchema,
		SampleVerifyRows:       sampleVerify,
		DryRun:                 req.DryRun,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_error", err.Error())
		return
	}
	if dryRunForced {
		res.DryRunForced = true
		res.DryRunReason = dryRunReason
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, tgtAsset.ID, tgtAsset.EnvTier, "migration", "migration_execute", riskForSQL(!req.DryRun, tgtAsset.EnvTier), clientIP(r), map[string]any{
		"sourceAssetId": srcAsset.ID,
		"targetAssetId": tgtAsset.ID,
		"dryRun":        req.DryRun,
		"dryRunForced":  dryRunForced,
		"succeeded":     res.SucceededObjects,
		"failed":        res.FailedObjects,
		"rowsMigrated":  res.TotalRowsMigrated,
	})
	writeJSON(w, http.StatusOK, res)
}
