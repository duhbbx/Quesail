package httpapi

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"regexp"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/sqlkernel"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

const sqlLintCustomPackSettingKey = "sql_lint_custom_pack"

type customLintPackRecord struct {
	YAMLText  string `json:"yamlText"`
	Enabled   bool   `json:"enabled"`
	UpdatedMs int64  `json:"updatedMs"`
	UpdatedBy string `json:"updatedBy,omitempty"`
}

func (s *Server) registerSQLKernelExtRoutes(mux *http.ServeMux) {
	mux.HandleFunc("GET /api/v1/sql-lint/custom-pack", s.rbac.Middleware("query:read", s.handleGetCustomLintPack))
	mux.HandleFunc("PUT /api/v1/sql-lint/custom-pack", s.rbac.Middleware("policies:manage", s.handlePutCustomLintPack))
	mux.HandleFunc("POST /api/v1/workbench/{assetId}/find-usages", s.rbac.Middleware("query:read", s.handleFindObjectUsages))
}

func (s *Server) loadCustomLintPack(ctx context.Context) customLintPackRecord {
	if s.store == nil {
		return customLintPackRecord{}
	}
	raw, err := s.store.GetSetting(ctx, sqlLintCustomPackSettingKey)
	if err != nil || strings.TrimSpace(raw) == "" {
		return customLintPackRecord{}
	}
	var rec customLintPackRecord
	if err := json.Unmarshal([]byte(raw), &rec); err != nil {
		return customLintPackRecord{}
	}
	return rec
}

func (s *Server) handleGetCustomLintPack(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	rec := s.loadCustomLintPack(r.Context())
	canEdit := p != nil && (p.IsSuperAdmin || p.HasCapability("policies:manage"))
	writeJSON(w, http.StatusOK, map[string]any{
		"yamlText":  rec.YAMLText,
		"enabled":   rec.Enabled,
		"updatedMs": rec.UpdatedMs,
		"updatedBy": rec.UpdatedBy,
		"canEdit":   canEdit,
	})
}

func (s *Server) handlePutCustomLintPack(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		YAMLText string `json:"yamlText"`
		Enabled  bool   `json:"enabled"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if len(req.YAMLText) > 256*1024 {
		writeError(w, http.StatusBadRequest, "payload_too_large", "自定义 Lint 规则包不能超过 256 KB")
		return
	}
	yamlText := strings.TrimSpace(req.YAMLText)
	if req.Enabled && yamlText != "" {
		if k := sqlkernel.Default(); k.Available() {
			resp, err := k.Lint(sqlkernel.LintRequest{
				Dialect:        "postgresql",
				SQL:            "SELECT 1;",
				LintConfigYAML: yamlText,
			})
			if err != nil {
				writeError(w, http.StatusBadRequest, "invalid_custom_pack", "规则包校验失败: "+err.Error())
				return
			}
			if !resp.OK && strings.TrimSpace(resp.Error) != "" {
				writeError(w, http.StatusBadRequest, "invalid_custom_pack", "规则包语法错误: "+resp.Error)
				return
			}
		}
	}
	rec := customLintPackRecord{
		YAMLText:  yamlText,
		Enabled:   req.Enabled,
		UpdatedMs: time.Now().UnixMilli(),
	}
	if p != nil {
		rec.UpdatedBy = p.User.Username
	}
	encoded, err := json.Marshal(rec)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "encode_failed", err.Error())
		return
	}
	if err := s.store.SetSetting(r.Context(), sqlLintCustomPackSettingKey, string(encoded)); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	if s.audit != nil && p != nil {
		_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "settings", "update_sql_lint_custom_pack", "medium", clientIP(r), map[string]any{
			"enabled": rec.Enabled,
			"bytes":   len(rec.YAMLText),
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"yamlText":  rec.YAMLText,
		"enabled":   rec.Enabled,
		"updatedMs": rec.UpdatedMs,
		"updatedBy": rec.UpdatedBy,
		"canEdit":   true,
	})
}

type objectUsageItem struct {
	Source  string `json:"source"` // saved_query | bi_report | schedule | pipeline | catalog_object
	ID      string `json:"id"`
	Title   string `json:"title"`
	Snippet string `json:"snippet"`
	Line    int    `json:"line"`
	Kind    string `json:"kind,omitempty"`
}

func findIdentifierMatches(sqlText string, objRe, colRe *regexp.Regexp) (int, string, bool) {
	if strings.TrimSpace(sqlText) == "" || !objRe.MatchString(sqlText) {
		return 0, "", false
	}
	if colRe != nil && !colRe.MatchString(sqlText) {
		return 0, "", false
	}
	targetRe := objRe
	if colRe != nil {
		targetRe = colRe
	}
	lines := strings.Split(sqlText, "\n")
	for i, line := range lines {
		if targetRe.MatchString(line) {
			snippet := strings.TrimSpace(line)
			if len(snippet) > 200 {
				snippet = snippet[:200] + "…"
			}
			return i + 1, snippet, true
		}
	}
	return 1, strings.TrimSpace(lines[0]), true
}

func compileIdentRegex(name string) (*regexp.Regexp, error) {
	clean := strings.TrimSpace(name)
	if clean == "" {
		return nil, fmt.Errorf("identifier is empty")
	}
	return regexp.Compile(`(?i)\b` + regexp.QuoteMeta(clean) + `\b`)
}

func (s *Server) handleFindObjectUsages(w http.ResponseWriter, r *http.Request) {
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		ObjectName string `json:"objectName"`
		Schema     string `json:"schema"`
		Database   string `json:"database"`
		ColumnName string `json:"columnName"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	objName := strings.TrimSpace(req.ObjectName)
	if objName == "" {
		writeError(w, http.StatusBadRequest, "bad_request", "objectName 不能为空")
		return
	}
	objRe, err := compileIdentRegex(objName)
	if err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	var colRe *regexp.Regexp
	colName := strings.TrimSpace(req.ColumnName)
	if colName != "" {
		colRe, err = compileIdentRegex(colName)
		if err != nil {
			writeError(w, http.StatusBadRequest, "bad_request", err.Error())
			return
		}
	}

	usages := make([]objectUsageItem, 0, 16)
	const maxUsages = 120
	username, userID := "", ""
	if p != nil {
		username = p.User.Username
		userID = p.User.ID
	}

	// 1. Saved queries
	if queries, err := s.store.ListSavedQueries(r.Context(), username); err == nil {
		for _, q := range queries {
			if len(usages) >= maxUsages {
				break
			}
			if q.AssetID != "" && q.AssetID != asset.ID {
				continue
			}
			if line, snippet, matched := findIdentifierMatches(q.SQLText, objRe, colRe); matched {
				usages = append(usages, objectUsageItem{
					Source:  "saved_query",
					ID:      q.ID,
					Title:   q.Title,
					Snippet: snippet,
					Line:    line,
					Kind:    q.Visibility,
				})
			}
		}
	}

	// 2. BI Reports
	if reports, err := s.store.ListBIReports(r.Context(), userID); err == nil {
		for _, rep := range reports {
			if len(usages) >= maxUsages {
				break
			}
			if rep.AssetID != "" && rep.AssetID != asset.ID {
				continue
			}
			if line, snippet, matched := findIdentifierMatches(rep.SQLText, objRe, colRe); matched {
				usages = append(usages, objectUsageItem{
					Source:  "bi_report",
					ID:      rep.ID,
					Title:   rep.ReportName,
					Snippet: snippet,
					Line:    line,
					Kind:    rep.ChartKind,
				})
			}
		}
	}

	// 3. Scheduled SQL Jobs
	if jobs, err := s.store.ListScheduledSQLJobs(r.Context()); err == nil {
		for _, j := range jobs {
			if len(usages) >= maxUsages {
				break
			}
			if j.AssetID != "" && j.AssetID != asset.ID {
				continue
			}
			if line, snippet, matched := findIdentifierMatches(j.SQLText, objRe, colRe); matched {
				usages = append(usages, objectUsageItem{
					Source:  "schedule",
					ID:      j.ID,
					Title:   j.JobName,
					Snippet: snippet,
					Line:    line,
					Kind:    j.CronExpr,
				})
			}
		}
	}

	// 4. Release Pipelines referencing this asset
	if pipes, err := s.store.ListReleasePipelines(r.Context(), 50); err == nil {
		for _, rp := range pipes {
			if len(usages) >= maxUsages {
				break
			}
			touchesAsset := false
			for _, st := range rp.Stages {
				if st.AssetID == asset.ID {
					touchesAsset = true
					break
				}
			}
			if !touchesAsset {
				continue
			}
			if line, snippet, matched := findIdentifierMatches(rp.SQLScript, objRe, colRe); matched {
				usages = append(usages, objectUsageItem{
					Source:  "pipeline",
					ID:      rp.ID,
					Title:   rp.Title,
					Snippet: snippet,
					Line:    line,
					Kind:    rp.ReleaseState,
				})
			}
		}
	}

	// 5. Best-effort live catalog views/functions/procedures scan (bounded 5s)
	catalogNote := ""
	if s.worker != nil && len(usages) < maxUsages {
		ctx, cancel := context.WithTimeout(r.Context(), 5*time.Second)
		defer cancel()
		if prof, err := s.inspection.BuildWorkerProfile(asset); err == nil {
			reqDB := firstString(strings.TrimSpace(req.Database), asset.DBName)
			reqSchema := strings.TrimSpace(req.Schema)
			parentNode := &worker.CatalogNode{Kind: "schema", Database: reqDB, Schema: reqSchema, Name: firstString(reqSchema, reqDB)}
			if reqSchema == "" {
				parentNode = &worker.CatalogNode{Kind: "database", Database: reqDB, Name: reqDB}
			}
			catRes, err := s.worker.Catalog(ctx, worker.CatalogParams{
				Profile: prof,
				Node:    parentNode,
			})
			if err != nil {
				catalogNote = "在线目录扫描已跳过: " + err.Error()
			} else {
				checked := 0
				for _, node := range catRes.Nodes {
					if checked >= 15 || len(usages) >= maxUsages {
						break
					}
					k := strings.ToLower(node.Kind)
					if k != "view" && k != "procedure" && k != "function" && k != "trigger" {
						continue
					}
					if strings.EqualFold(node.Name, objName) {
						continue
					}
					checked++
					srcRes, srcErr := s.worker.ObjectSource(ctx, worker.ObjectSourceParams{
						Profile: prof,
						Node: worker.CatalogNode{
							Database: firstString(node.Database, reqDB),
							Schema:   firstString(node.Schema, reqSchema),
							Kind:     k,
							Name:     node.Name,
						},
					})
					if srcErr == nil && srcRes.SQL != "" {
						if line, snippet, matched := findIdentifierMatches(srcRes.SQL, objRe, colRe); matched {
							usages = append(usages, objectUsageItem{
								Source:  "catalog_object",
								ID:      k + ":" + node.Name,
								Title:   node.Name,
								Snippet: snippet,
								Line:    line,
								Kind:    k,
							})
						}
					}
				}
			}
		} else {
			catalogNote = "在线目录扫描已跳过: 凭据解析失败"
		}
	}

	writeJSON(w, http.StatusOK, map[string]any{
		"objectName":  objName,
		"columnName":  colName,
		"schema":      strings.TrimSpace(req.Schema),
		"totalCount":  len(usages),
		"usages":      usages,
		"catalogNote": catalogNote,
	})
}
