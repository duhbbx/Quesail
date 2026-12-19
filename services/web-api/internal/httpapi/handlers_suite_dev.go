package httpapi

import (
	"bufio"
	"context"
	"encoding/csv"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"regexp"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/datamask"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/inspection"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func (s *Server) handleWorkbenchSymbolInfo(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		Database         string `json:"database"`
		Schema           string `json:"schema"`
		SQL              string `json:"sql"`
		Cursor           int    `json:"cursor"`
		Symbol           string `json:"symbol"`
		CollectIfMissing bool   `json:"collectIfMissing"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), req.Database, "")
	if !ok {
		return
	}
	targetDB := firstString(req.Database, asset.DBName)
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	prof.ReadOnly = true
	if targetDB != "" {
		prof.Database = targetDB
	}
	res, err := s.worker.SymbolInfo(r.Context(), worker.SymbolInfoParams{
		Driver:           asset.DriverKey,
		Database:         targetDB,
		Schema:           req.Schema,
		SQL:              req.SQL,
		Cursor:           req.Cursor,
		Symbol:           req.Symbol,
		TenantUserID:     p.User.ID,
		ConnectionID:     asset.ID,
		Profile:          &prof,
		CollectIfMissing: req.CollectIfMissing,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_symbol_info_failed", err.Error())
		return
	}
	if !p.IsSuperAdmin && res.Found && res.TableName != "" {
		allowed, _ := s.rbac.CanAccessAsset(r.Context(), p, asset, targetDB, res.TableName)
		if !allowed {
			res = worker.SymbolInfoResult{Found: false, Name: res.Name, From: res.From, To: res.To}
		}
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchOptimizeSQL(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		Database string `json:"database"`
		Schema   string `json:"schema"`
		SQL      string `json:"sql"`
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
	targetDB := firstString(req.Database, asset.DBName)
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	prof.ReadOnly = true
	if targetDB != "" {
		prof.Database = targetDB
	}
	res, err := s.worker.OptimizeSQL(r.Context(), worker.OptimizeSQLParams{
		Driver:       asset.DriverKey,
		Database:     targetDB,
		Schema:       req.Schema,
		SQL:          req.SQL,
		TenantUserID: p.User.ID,
		ConnectionID: asset.ID,
		Profile:      &prof,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_optimize_sql_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleWorkbenchConvertSQL(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		SourceDriver string `json:"sourceDriver"`
		TargetDriver string `json:"targetDriver"`
		Database     string `json:"database"`
		Schema       string `json:"schema"`
		SQL          string `json:"sql"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.SQL) == "" {
		writeError(w, http.StatusBadRequest, "empty_sql", "SQL 语句不能为空")
		return
	}
	if strings.TrimSpace(req.TargetDriver) == "" {
		writeError(w, http.StatusBadRequest, "missing_target_driver", "目标方言不能为空")
		return
	}
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), req.Database, "")
	if !ok {
		return
	}
	targetDB := firstString(req.Database, asset.DBName)
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	prof.ReadOnly = true
	if targetDB != "" {
		prof.Database = targetDB
	}
	srcDriver := firstString(strings.TrimSpace(req.SourceDriver), asset.DriverKey)
	res, err := s.worker.ConvertSQL(r.Context(), worker.ConvertSQLParams{
		SourceDriver: srcDriver,
		TargetDriver: strings.TrimSpace(req.TargetDriver),
		Database:     targetDB,
		Schema:       req.Schema,
		SQL:          req.SQL,
		TenantUserID: p.User.ID,
		ConnectionID: asset.ID,
		Profile:      &prof,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_convert_sql_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

type depGraphNode struct {
	ID     string `json:"id"`
	Name   string `json:"name"`
	Kind   string `json:"kind"`
	Schema string `json:"schema"`
}

type depGraphEdge struct {
	From     string `json:"from"`
	To       string `json:"to"`
	Relation string `json:"relation"`
}

func (s *Server) handleWorkbenchDependencies(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	database := r.URL.Query().Get("database")
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), database, "")
	if !ok {
		return
	}
	targetDB := firstString(database, asset.DBName)
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	prof.ReadOnly = true
	if targetDB != "" {
		prof.Database = targetDB
	}

	nodesMap := make(map[string]depGraphNode)
	catalogNodes := make(map[string]worker.CatalogNode)
	addNode := func(kind, schema, name string) string {
		if name == "" {
			return ""
		}
		if kind == "" {
			kind = "table"
		}
		id := kind + ":" + schema + ":" + name
		if _, exists := nodesMap[id]; !exists {
			nodesMap[id] = depGraphNode{
				ID:     id,
				Name:   name,
				Kind:   kind,
				Schema: schema,
			}
		}
		return id
	}

	if depRes, depErr := s.worker.ObjectDependencies(r.Context(), worker.ObjectDependenciesParams{
		RequestID:     db.NewUUIDv7(),
		TenantUserID:  p.User.ID,
		Profile:       prof,
		Database:      targetDB,
		CompleteGraph: true,
	}); depErr == nil && depRes.Error == "" && (depRes.Metadata || len(depRes.Edges) > 0) {
		nativeEdges := make([]depGraphEdge, 0, len(depRes.Edges))
		edgeSeen := make(map[string]bool)
		objAllowed := func(o worker.CatalogDependencyObject) bool {
			if strings.TrimSpace(o.Object) == "" {
				return false
			}
			if p.IsSuperAdmin {
				return true
			}
			k := strings.ToLower(o.Kind)
			if k == "table" || k == "view" || k == "materializedview" {
				allowed, _ := s.rbac.CanAccessAsset(r.Context(), p, asset, firstString(o.Database, targetDB), o.Object)
				return allowed
			}
			return true
		}
		for _, edge := range depRes.Edges {
			if !objAllowed(edge.Dependent) || !objAllowed(edge.Referenced) {
				continue
			}
			fromID := addNode(firstString(edge.Dependent.Kind, "object"), edge.Dependent.Schema, edge.Dependent.Object)
			toID := addNode(firstString(edge.Referenced.Kind, "object"), edge.Referenced.Schema, edge.Referenced.Object)
			if fromID == "" || toID == "" || fromID == toID {
				continue
			}
			ek := fromID + "->" + toID
			if !edgeSeen[ek] {
				edgeSeen[ek] = true
				rel := "references"
				if edge.Dependent.Detail != "" {
					rel = edge.Dependent.Detail
				}
				nativeEdges = append(nativeEdges, depGraphEdge{
					From:     fromID,
					To:       toID,
					Relation: rel,
				})
			}
		}
		nativeNodes := make([]depGraphNode, 0, len(nodesMap))
		for _, n := range nodesMap {
			nativeNodes = append(nativeNodes, n)
		}
		writeJSON(w, http.StatusOK, map[string]any{
			"nodes":     nativeNodes,
			"edges":     nativeEdges,
			"source":    "worker_native",
			"truncated": depRes.Truncated,
			"warning":   depRes.Warning,
		})
		return
	}

	schemaRes, err := s.worker.Schema(r.Context(), worker.SchemaParams{
		RequestID:    db.NewUUIDv7(),
		TenantUserID: p.User.ID,
		Profile:      prof,
		Database:     targetDB,
	})
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_schema_failed", err.Error())
		return
	}
	catRes, _ := s.worker.Catalog(r.Context(), worker.CatalogParams{
		RequestID:    db.NewUUIDv7(),
		TenantUserID: p.User.ID,
		Profile:      prof,
	})

	for _, tbl := range schemaRes.Tables {
		if !p.IsSuperAdmin {
			allowed, _ := s.rbac.CanAccessAsset(r.Context(), p, asset, targetDB, tbl.Name)
			if !allowed {
				continue
			}
		}
		addNode(firstString(tbl.Kind, "table"), tbl.Schema, tbl.Name)
	}
	for _, cn := range catRes.Nodes {
		switch cn.Kind {
		case "table", "view", "materializedView", "function", "procedure", "trigger":
			objName := firstString(cn.Object, cn.Name)
			if !p.IsSuperAdmin && (cn.Kind == "table" || cn.Kind == "view" || cn.Kind == "materializedView") {
				allowed, _ := s.rbac.CanAccessAsset(r.Context(), p, asset, firstString(cn.Database, targetDB), objName)
				if !allowed {
					continue
				}
			}
			id := addNode(cn.Kind, cn.Schema, objName)
			if id != "" {
				catalogNodes[id] = cn
			}
		}
	}

	nodes := make([]depGraphNode, 0, len(nodesMap))
	nameToIDs := make(map[string][]string)
	for id, n := range nodesMap {
		nodes = append(nodes, n)
		lower := strings.ToLower(n.Name)
		nameToIDs[lower] = append(nameToIDs[lower], id)
	}

	// Inspect SQL source on views/routines/triggers (bounded to 50 objects) to extract edges.
	edges := make([]depGraphEdge, 0)
	edgeSeen := make(map[string]bool)
	sourceCount := 0
	for id, n := range nodesMap {
		if sourceCount >= 50 {
			break
		}
		if n.Kind != "view" && n.Kind != "materializedView" && n.Kind != "function" && n.Kind != "procedure" && n.Kind != "trigger" {
			continue
		}
		sourceCount++
		cn, ok := catalogNodes[id]
		if !ok {
			cn = worker.CatalogNode{
				Kind:     n.Kind,
				Name:     n.Name,
				Database: targetDB,
				Schema:   n.Schema,
				Object:   n.Name,
			}
		}
		srcRes, srcErr := s.worker.ObjectSource(r.Context(), worker.ObjectSourceParams{
			RequestID:    db.NewUUIDv7(),
			TenantUserID: p.User.ID,
			Profile:      prof,
			Node:         cn,
		})
		if srcErr != nil || strings.TrimSpace(srcRes.SQL) == "" {
			continue
		}
		sqlLower := strings.ToLower(srcRes.SQL)
		for targetName, targetIDs := range nameToIDs {
			if targetName == strings.ToLower(n.Name) || len(targetName) < 2 {
				continue
			}
			re, err := regexp.Compile(`\b` + regexp.QuoteMeta(targetName) + `\b`)
			if err != nil || !re.MatchString(sqlLower) {
				continue
			}
			for _, tid := range targetIDs {
				if tid == id {
					continue
				}
				ek := id + "->" + tid
				if !edgeSeen[ek] {
					edgeSeen[ek] = true
					edges = append(edges, depGraphEdge{
						From:     id,
						To:       tid,
						Relation: "references",
					})
				}
			}
		}
	}

	writeJSON(w, http.StatusOK, map[string]any{
		"nodes": nodes,
		"edges": edges,
	})
}

// ---------------- Async Masked Exports ----------------

func (s *Server) exportBaseDir() string {
	if strings.TrimSpace(s.dataDir) != "" {
		return s.dataDir
	}
	return os.TempDir()
}

func (s *Server) handleListExports(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	createdBy := p.User.Username
	if p.IsSuperAdmin {
		createdBy = ""
	}
	items, err := s.store.ListExportJobs(r.Context(), createdBy, 50)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleCreateExport(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		Database string `json:"database"`
		Format   string `json:"format"`
		SQL      string `json:"sql"`
		MaxRows  int    `json:"maxRows"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.SQL) == "" {
		writeError(w, http.StatusBadRequest, "empty_sql", "导出 SQL 语句不能为空")
		return
	}
	if isWriteStatement(req.SQL) {
		writeError(w, http.StatusForbidden, "export_write_forbidden", "导出任务仅支持只读查询语句")
		return
	}
	format := strings.ToLower(strings.TrimSpace(req.Format))
	if format == "" {
		format = "csv"
	}
	if format != "csv" && format != "jsonl" && format != "sql" {
		writeError(w, http.StatusBadRequest, "invalid_format", "仅支持 csv / jsonl / sql 导出格式")
		return
	}
	maxRows := req.MaxRows
	if maxRows <= 0 {
		maxRows = 10000
	}
	if maxRows > 50000 {
		maxRows = 50000
	}

	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), req.Database, "")
	if !ok {
		return
	}
	targetDB := firstString(req.Database, asset.DBName)
	job, err := s.store.CreateExportJob(r.Context(), db.ExportJob{
		AssetID:      asset.ID,
		DatabaseName: targetDB,
		Format:       format,
		SQLText:      req.SQL,
		Status:       "pending",
		CreatedBy:    p.User.Username,
	})
	if err != nil {
		writeError(w, http.StatusInternalServerError, "create_export_failed", err.Error())
		return
	}

	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, asset.ID, asset.EnvTier, "export", "create_export", "medium", clientIP(r), map[string]any{
		"exportId": job.ID,
		"format":   job.Format,
		"maxRows":  maxRows,
	})
	s.recordExfiltrationCheck(r.Context(), p, asset, "export", int64(maxRows), clientIP(r))

	go s.runExportJob(job, asset, p, maxRows, clientIP(r))
	writeJSON(w, http.StatusCreated, map[string]any{"job": job})
}

func (s *Server) stegoSecretKey() []byte {
	if len(s.cfg.JWTSecret) > 0 {
		return s.cfg.JWTSecret
	}
	if len(s.cfg.MasterKey) > 0 {
		return s.cfg.MasterKey
	}
	return []byte("quesail-stego-signing-key")
}

func (s *Server) handleDecodeExportWatermark(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Text string `json:"text"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.Text) == "" {
		writeError(w, http.StatusBadRequest, "missing_text", "请粘贴待溯源的导出文本片段")
		return
	}
	res, err := datamask.DecodeStegoWatermark(req.Text, s.stegoSecretKey())
	if err != nil {
		writeError(w, http.StatusUnprocessableEntity, "watermark_not_found", err.Error())
		return
	}
	var job *db.ExportJob
	if res.Payload.ExportID != "" {
		if found, jErr := s.store.GetExportJob(r.Context(), res.Payload.ExportID); jErr == nil {
			job = &found
		}
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"decoded": res,
		"job":     job,
	})
}

func (s *Server) runExportJob(job db.ExportJob, asset db.Asset, principal *rbac.Principal, maxRows int, reqIP string) {
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Minute)
	defer cancel()

	job.Status = "running"
	_ = s.store.UpdateExportJob(ctx, job)

	fail := func(err error) {
		job.Status = "failed"
		job.ErrorMsg = err.Error()
		_ = s.store.UpdateExportJob(ctx, job)
	}

	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		fail(err)
		return
	}
	prof.ReadOnly = true
	if job.DatabaseName != "" {
		prof.Database = job.DatabaseName
	}

	qRes, err := s.worker.Query(ctx, worker.QueryParams{
		RequestID:    db.NewUUIDv7(),
		TenantUserID: principal.User.ID,
		Profile:      prof,
		Database:     job.DatabaseName,
		SQL:          job.SQLText,
		TicketExec:   false,
		Limits: worker.QueryLimits{
			MaxRows:      maxRows,
			MaxBytes:     64 * 1024 * 1024,
			MaxCellBytes: 65536,
		},
	})
	if err != nil {
		fail(err)
		return
	}
	if qRes.Error != "" {
		fail(errors.New(qRes.Error))
		return
	}

	maskedRows, maskCount, _, _ := s.applyDynamicMasking(ctx, principal, asset, job.DatabaseName, "", qRes.Columns, qRes.Rows)

	ext := "." + job.Format
	outPath := filepath.Join(s.exportBaseDir(), "exports", job.ID+ext)
	if err := os.MkdirAll(filepath.Dir(outPath), 0o755); err != nil {
		fail(err)
		return
	}
	f, err := os.Create(outPath)
	if err != nil {
		fail(err)
		return
	}

	stegoPayload := datamask.StegoPayload{
		ExportID: job.ID,
		UserID:   principal.User.ID,
		Username: principal.User.Username,
		AssetID:  asset.ID,
		EnvTier:  asset.EnvTier,
		ClientIP: reqIP,
		TsMs:     time.Now().UnixMilli(),
	}
	zwWatermark := datamask.EncodeStegoWatermark(stegoPayload, s.stegoSecretKey())
	tagToken := datamask.EncodeStegoToken(stegoPayload, s.stegoSecretKey())

	bw := bufio.NewWriterSize(f, 256*1024)
	writeErr := writeExportPayloadWithWatermark(bw, job.Format, qRes.Columns, maskedRows, zwWatermark, tagToken)
	flushErr := bw.Flush()
	closeErr := f.Close()
	if writeErr != nil || flushErr != nil || closeErr != nil {
		_ = os.Remove(outPath)
		if writeErr != nil {
			fail(writeErr)
		} else if flushErr != nil {
			fail(flushErr)
		} else {
			fail(closeErr)
		}
		return
	}

	job.FilePath = outPath
	job.RowCount = int64(len(maskedRows))
	job.MaskCount = maskCount
	job.Status = "completed"
	_ = s.store.UpdateExportJob(ctx, job)
}

func writeExportPayload(w io.Writer, format string, columns []string, rows [][]any) error {
	return writeExportPayloadWithWatermark(w, format, columns, rows, "", "")
}

func writeExportPayloadWithWatermark(w io.Writer, format string, columns []string, rows [][]any, zwWatermark, tagToken string) error {
	switch format {
	case "csv":
		cw := csv.NewWriter(w)
		if len(columns) > 0 {
			header := append([]string(nil), columns...)
			if zwWatermark != "" {
				header[0] = header[0] + zwWatermark
			}
			if err := cw.Write(header); err != nil {
				return err
			}
		}
		for _, row := range rows {
			rec := make([]string, len(row))
			for i, v := range row {
				if v != nil {
					rec[i] = fmt.Sprintf("%v", v)
				}
			}
			if err := cw.Write(rec); err != nil {
				return err
			}
		}
		cw.Flush()
		return cw.Error()

	case "jsonl":
		if len(rows) == 0 && tagToken != "" {
			line, _ := json.Marshal(map[string]any{"_qs_wm": tagToken})
			_, err := w.Write(append(line, '\n'))
			return err
		}
		for idx, row := range rows {
			obj := make(map[string]any, len(columns)+1)
			for i, col := range columns {
				var val any
				if i < len(row) {
					val = row[i]
				}
				obj[col] = val
			}
			if idx == 0 && tagToken != "" {
				obj["_qs_wm"] = tagToken
			}
			b, err := json.Marshal(obj)
			if err != nil {
				return err
			}
			if _, err := w.Write(append(b, '\n')); err != nil {
				return err
			}
		}
		return nil

	case "sql":
		if tagToken != "" {
			if _, err := io.WriteString(w, fmt.Sprintf("-- Quesail Export Watermark qs-wm:%s%s\n", tagToken, zwWatermark)); err != nil {
				return err
			}
		}
		colsSQL := strings.Join(columns, ", ")
		for _, row := range rows {
			vals := make([]string, len(columns))
			for i := range columns {
				var v any
				if i < len(row) {
					v = row[i]
				}
				vals[i] = formatSQLLiteral(v)
			}
			line := fmt.Sprintf("INSERT INTO export_data (%s) VALUES (%s);\n", colsSQL, strings.Join(vals, ", "))
			if _, err := io.WriteString(w, line); err != nil {
				return err
			}
		}
		return nil

	default:
		return fmt.Errorf("unsupported export format: %s", format)
	}
}

func (s *Server) handleDownloadExport(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	job, err := s.store.GetExportJob(r.Context(), r.PathValue("exportId"))
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "导出任务不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	if !p.IsSuperAdmin && job.CreatedBy != p.User.Username {
		writeError(w, http.StatusForbidden, "forbidden", "无权下载其他用户的导出文件")
		return
	}
	if job.Status != "completed" || job.FilePath == "" {
		writeError(w, http.StatusConflict, "export_not_ready", "导出任务尚未完成")
		return
	}
	f, err := os.Open(job.FilePath)
	if err != nil {
		writeError(w, http.StatusNotFound, "export_file_missing", "导出文件已不存在")
		return
	}
	defer f.Close()

	stat, _ := f.Stat()
	modTime := time.Now()
	if stat != nil {
		modTime = stat.ModTime()
	}
	ctype := "text/csv; charset=utf-8"
	switch job.Format {
	case "jsonl":
		ctype = "application/x-ndjson; charset=utf-8"
	case "sql":
		ctype = "application/sql; charset=utf-8"
	}
	filename := fmt.Sprintf("export-%s.%s", job.ID, job.Format)
	w.Header().Set("Content-Type", ctype)
	w.Header().Set("Content-Disposition", fmt.Sprintf(`attachment; filename="%s"`, filename))
	w.Header().Set("X-Quesail-Stego-Watermark", "enabled")
	http.ServeContent(w, r, filename, modTime, f)
}

// ---------------- Scheduled SQL Jobs ----------------

func formatScheduledSQLItem(j db.ScheduledSQLJob) map[string]any {
	return map[string]any{
		"id":          j.ID,
		"jobName":     j.JobName,
		"name":        j.JobName,
		"assetId":     j.AssetID,
		"database":    j.DatabaseName,
		"cronExpr":    j.CronExpr,
		"sql":         j.SQLText,
		"channelId":   j.ChannelID,
		"enabled":     j.Enabled,
		"isEnabled":   j.Enabled,
		"lastRunMs":   j.LastRunMs,
		"lastStatus":  j.LastStatus,
		"lastSummary": j.LastSummary,
		"lastMessage": j.LastSummary,
		"createdBy":   j.CreatedBy,
		"createdMs":   j.CreatedMs,
	}
}

func (s *Server) handleListScheduledSQL(w http.ResponseWriter, r *http.Request) {
	items, err := s.store.ListScheduledSQLJobs(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	out := make([]map[string]any, 0, len(items))
	for _, item := range items {
		out = append(out, formatScheduledSQLItem(item))
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": out})
}

func (s *Server) handleUpsertScheduledSQL(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var raw struct {
		db.ScheduledSQLJob
		Name      string `json:"name"`
		IsEnabled *bool  `json:"isEnabled"`
	}
	if err := decodeJSON(r, &raw); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	req := raw.ScheduledSQLJob
	req.JobName = firstString(req.JobName, raw.Name)
	if raw.IsEnabled != nil {
		req.Enabled = *raw.IsEnabled
	}
	if strings.TrimSpace(req.JobName) == "" || strings.TrimSpace(req.AssetID) == "" || strings.TrimSpace(req.SQLText) == "" {
		writeError(w, http.StatusBadRequest, "missing_fields", "任务名称、资产和 SQL 不能为空")
		return
	}
	if _, err := inspection.ParseCron(req.CronExpr); err != nil {
		writeError(w, http.StatusBadRequest, "invalid_cron", "Cron 表达式无效: "+err.Error())
		return
	}
	asset, ok := s.loadAuthorizedAsset(w, r, req.AssetID, req.DatabaseName, "")
	if !ok {
		return
	}
	if isWriteStatement(req.SQLText) {
		envPol, _ := s.store.GetEnvPolicy(r.Context(), asset.EnvTier)
		if asset.ReadOnly || envPol.RequireTicket || !p.HasCapability("query:write_direct") {
			writeError(w, http.StatusForbidden, "write_forbidden", "当前环境或角色禁止定时执行写操作 SQL")
			return
		}
	}
	req.CreatedBy = p.User.Username
	saved, err := s.store.UpsertScheduledSQLJob(r.Context(), req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, asset.ID, asset.EnvTier, "query", "upsert_scheduled_sql", "low", clientIP(r), map[string]any{
		"jobId": saved.ID,
		"cron":  saved.CronExpr,
	})
	writeJSON(w, http.StatusCreated, map[string]any{"item": formatScheduledSQLItem(saved)})
}

func (s *Server) handleDeleteScheduledSQL(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	id := r.PathValue("jobId")
	job, err := s.store.GetScheduledSQLJob(r.Context(), id)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "定时 SQL 任务不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	if !p.IsSuperAdmin && job.CreatedBy != p.User.Username {
		writeError(w, http.StatusForbidden, "forbidden", "仅创建者或超级管理员可删除定时任务")
		return
	}
	if err := s.store.DeleteScheduledSQLJob(r.Context(), id); err != nil {
		writeError(w, http.StatusInternalServerError, "delete_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true})
}

func (s *Server) handleRunScheduledSQL(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	job, err := s.store.GetScheduledSQLJob(r.Context(), r.PathValue("jobId"))
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "定时 SQL 任务不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	asset, ok := s.loadAuthorizedAsset(w, r, job.AssetID, job.DatabaseName, "")
	if !ok {
		return
	}
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	isWrite := isWriteStatement(job.SQLText)
	if isWrite {
		envPol, _ := s.store.GetEnvPolicy(r.Context(), asset.EnvTier)
		if asset.ReadOnly || envPol.RequireTicket || !p.HasCapability("query:write_direct") {
			writeError(w, http.StatusForbidden, "write_forbidden", "当前环境或角色禁止直接执行写操作 SQL")
			return
		}
		prof.ReadOnly = false
	} else {
		prof.ReadOnly = true
	}
	targetDB := firstString(job.DatabaseName, asset.DBName)
	if targetDB != "" {
		prof.Database = targetDB
	}

	qRes, qErr := s.worker.Query(r.Context(), worker.QueryParams{
		RequestID:    db.NewUUIDv7(),
		TenantUserID: p.User.ID,
		Profile:      prof,
		Database:     targetDB,
		SQL:          job.SQLText,
		TicketExec:   false,
		Limits:       worker.QueryLimits{MaxRows: 1000, MaxBytes: 4 * 1024 * 1024, MaxCellBytes: 65536},
	})

	job.LastRunMs = time.Now().UnixMilli()
	if qErr != nil || qRes.Error != "" {
		job.LastStatus = "failed"
		if qErr != nil {
			job.LastSummary = qErr.Error()
		} else {
			job.LastSummary = qRes.Error
		}
	} else {
		maskedRows, _, _, _ := s.applyDynamicMasking(r.Context(), p, asset, targetDB, "", qRes.Columns, qRes.Rows)
		qRes.Rows = maskedRows
		job.LastStatus = "succeeded"
		job.LastSummary = fmt.Sprintf("rows=%d, affected=%d, elapsed=%dms", len(qRes.Rows), qRes.AffectedRows, qRes.ElapsedMs)
	}

	updated, err := s.store.UpsertScheduledSQLJob(r.Context(), job)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "update_failed", err.Error())
		return
	}

	if updated.ChannelID != "" {
		if ch, chErr := s.store.GetNotificationChannel(r.Context(), updated.ChannelID); chErr == nil && ch.Enabled {
			_ = dispatchNotification(r.Context(), ch,
				fmt.Sprintf("定时 SQL 执行结果: %s (%s)", updated.JobName, updated.LastStatus),
				updated.LastSummary,
			)
		}
	}

	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, asset.ID, asset.EnvTier, "query", "run_scheduled_sql", riskForSQL(isWrite, asset.EnvTier), clientIP(r), map[string]any{
		"jobId":   updated.ID,
		"status":  updated.LastStatus,
		"summary": updated.LastSummary,
	})

	if qErr != nil {
		writeError(w, http.StatusBadGateway, "scheduled_sql_failed", qErr.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"item":    formatScheduledSQLItem(updated),
		"message": updated.LastSummary,
		"result":  qRes,
	})
}
