package httpapi

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

const schemaSnapshotsSettingKey = "schema_snapshots_v1"

// SchemaSnapshot stores a lightweight DDL snapshot for historical comparison and rollback.
type SchemaSnapshot struct {
	ID        string `json:"id"`
	AssetID   string `json:"assetId"`
	AssetName string `json:"assetName,omitempty"`
	Database  string `json:"database,omitempty"`
	Schema    string `json:"schema,omitempty"`
	TableName string `json:"tableName"`
	DDLSQL    string `json:"ddlSql"`
	Source    string `json:"source"` // manual | ticket | scheduled
	TicketID  string `json:"ticketId,omitempty"`
	TicketNo  string `json:"ticketNo,omitempty"`
	Note      string `json:"note,omitempty"`
	CreatedBy string `json:"createdBy,omitempty"`
	CreatedMs int64  `json:"createdMs"`
}

func (s *Server) registerSchemaTimeMachineRoutes(mux *http.ServeMux) {
	mux.HandleFunc("GET /api/v1/schema-history", s.rbac.Middleware("query:read", s.handleListSchemaSnapshots))
	mux.HandleFunc("POST /api/v1/schema-history/capture", s.rbac.Middleware("query:read", s.handleCaptureSchemaSnapshot))
	mux.HandleFunc("POST /api/v1/schema-history/diff", s.rbac.Middleware("query:read", s.handleDiffSchemaSnapshots))
	mux.HandleFunc("DELETE /api/v1/schema-history/{id}", s.rbac.Middleware("query:read", s.handleDeleteSchemaSnapshot))
}

func (s *Server) loadSchemaSnapshots(ctx context.Context) []SchemaSnapshot {
	if s.store == nil {
		return []SchemaSnapshot{}
	}
	raw, err := s.store.GetSetting(ctx, schemaSnapshotsSettingKey)
	if err != nil || strings.TrimSpace(raw) == "" {
		return []SchemaSnapshot{}
	}
	var out []SchemaSnapshot
	if err := json.Unmarshal([]byte(raw), &out); err != nil {
		return []SchemaSnapshot{}
	}
	return out
}

func (s *Server) saveSchemaSnapshots(ctx context.Context, list []SchemaSnapshot) error {
	if len(list) > 300 {
		list = list[:300]
	}
	raw, err := json.Marshal(list)
	if err != nil {
		return err
	}
	return s.store.SetSetting(ctx, schemaSnapshotsSettingKey, string(raw))
}

func (s *Server) handleListSchemaSnapshots(w http.ResponseWriter, r *http.Request) {
	assetFilter := strings.TrimSpace(r.URL.Query().Get("assetId"))
	tableFilter := strings.ToLower(strings.TrimSpace(r.URL.Query().Get("tableName")))
	all := s.loadSchemaSnapshots(r.Context())
	out := make([]SchemaSnapshot, 0, len(all))
	for _, snap := range all {
		if assetFilter != "" && snap.AssetID != assetFilter {
			continue
		}
		if tableFilter != "" && !strings.Contains(strings.ToLower(snap.TableName), tableFilter) {
			continue
		}
		out = append(out, snap)
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": out})
}

func (s *Server) handleCaptureSchemaSnapshot(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		AssetID   string `json:"assetId"`
		AssetName string `json:"assetName"`
		Database  string `json:"database"`
		Schema    string `json:"schema"`
		TableName string `json:"tableName"`
		DDLSQL    string `json:"ddlSql"`
		Source    string `json:"source"`
		TicketID  string `json:"ticketId"`
		TicketNo  string `json:"ticketNo"`
		Note      string `json:"note"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.TableName) == "" {
		writeError(w, http.StatusBadRequest, "bad_request", "tableName 不能为空")
		return
	}
	ddl := strings.TrimSpace(req.DDLSQL)
	if ddl == "" && req.AssetID != "" && s.worker != nil {
		asset, ok := s.loadAuthorizedAsset(w, r, req.AssetID, "", "")
		if !ok {
			return
		}
		req.AssetName = firstString(req.AssetName, asset.AssetName)
		if prof, err := s.inspection.BuildWorkerProfile(asset); err == nil {
			ctx, cancel := context.WithTimeout(r.Context(), 10*time.Second)
			srcRes, srcErr := s.worker.ObjectSource(ctx, worker.ObjectSourceParams{
				Profile: prof,
				Node: worker.CatalogNode{
					Database: firstString(req.Database, asset.DBName),
					Schema:   req.Schema,
					Kind:     "table",
					Name:     req.TableName,
				},
			})
			cancel()
			if srcErr == nil && strings.TrimSpace(srcRes.SQL) != "" {
				ddl = strings.TrimSpace(srcRes.SQL)
			}
		}
	}
	if ddl == "" {
		writeError(w, http.StatusBadRequest, "ddl_empty", "未能采集到 DDL，请检查连接或手动粘贴 DDL 快照")
		return
	}
	src := firstString(strings.TrimSpace(req.Source), "manual")
	snap := SchemaSnapshot{
		ID:        db.NewUUIDv7(),
		AssetID:   req.AssetID,
		AssetName: req.AssetName,
		Database:  req.Database,
		Schema:    req.Schema,
		TableName: strings.TrimSpace(req.TableName),
		DDLSQL:    ddl,
		Source:    src,
		TicketID:  req.TicketID,
		TicketNo:  req.TicketNo,
		Note:      req.Note,
		CreatedMs: time.Now().UnixMilli(),
	}
	if p != nil {
		snap.CreatedBy = firstString(p.User.DisplayName, p.User.Username)
	}
	all := append([]SchemaSnapshot{snap}, s.loadSchemaSnapshots(r.Context())...)
	if err := s.saveSchemaSnapshots(r.Context(), all); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"item": snap})
}

type ddlDiffLine struct {
	Type string `json:"type"` // same | added | removed
	Text string `json:"text"`
}

func computeDDLDiff(fromSQL, toSQL, tableName string) ([]ddlDiffLine, int, int, string) {
	fromLines := strings.Split(strings.ReplaceAll(fromSQL, "\r\n", "\n"), "\n")
	toLines := strings.Split(strings.ReplaceAll(toSQL, "\r\n", "\n"), "\n")
	fromSet := map[string]int{}
	toSet := map[string]int{}
	for _, l := range fromLines {
		t := strings.TrimSpace(l)
		if t != "" {
			fromSet[t]++
		}
	}
	for _, l := range toLines {
		t := strings.TrimSpace(l)
		if t != "" {
			toSet[t]++
		}
	}
	lines := make([]ddlDiffLine, 0, len(fromLines)+len(toLines))
	added, removed := 0, 0
	var rollbackLines []string
	rollbackLines = append(rollbackLines, fmt.Sprintf("-- Schema Time Machine 回滚 DDL 草案（表：%s）", tableName))

	for _, l := range fromLines {
		t := strings.TrimSpace(l)
		if t != "" && toSet[t] == 0 {
			lines = append(lines, ddlDiffLine{Type: "removed", Text: l})
			removed++
			colHint := strings.TrimSuffix(t, ",")
			rollbackLines = append(rollbackLines, fmt.Sprintf("ALTER TABLE %s ADD COLUMN %s;", tableName, colHint))
		} else {
			lines = append(lines, ddlDiffLine{Type: "same", Text: l})
		}
	}
	for _, l := range toLines {
		t := strings.TrimSpace(l)
		if t != "" && fromSet[t] == 0 {
			lines = append(lines, ddlDiffLine{Type: "added", Text: l})
			added++
			parts := strings.Fields(t)
			if len(parts) > 0 {
				colName := strings.Trim(parts[0], "`\"")
				if !strings.HasPrefix(strings.ToUpper(colName), "CONSTRAINT") &&
					!strings.HasPrefix(strings.ToUpper(colName), "PRIMARY") &&
					!strings.HasPrefix(strings.ToUpper(colName), "CREATE") &&
					colName != ");" && colName != ")" {
					rollbackLines = append(rollbackLines, fmt.Sprintf("ALTER TABLE %s DROP COLUMN %s;", tableName, colName))
				}
			}
		}
	}
	rollbackLines = append(rollbackLines, "", "-- 原始目标版本 DDL 参考:", fromSQL)
	return lines, added, removed, strings.Join(rollbackLines, "\n")
}

func (s *Server) handleDiffSchemaSnapshots(w http.ResponseWriter, r *http.Request) {
	var req struct {
		FromSnapshotID string `json:"fromSnapshotId"`
		ToSnapshotID   string `json:"toSnapshotId"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	all := s.loadSchemaSnapshots(r.Context())
	var fromSnap, toSnap *SchemaSnapshot
	for i := range all {
		if all[i].ID == req.FromSnapshotID {
			fromSnap = &all[i]
		}
		if all[i].ID == req.ToSnapshotID {
			toSnap = &all[i]
		}
	}
	if fromSnap == nil || toSnap == nil {
		writeError(w, http.StatusNotFound, "not_found", "未找到指定历史快照")
		return
	}
	lines, added, removed, rollbackSQL := computeDDLDiff(fromSnap.DDLSQL, toSnap.DDLSQL, fromSnap.TableName)
	writeJSON(w, http.StatusOK, map[string]any{
		"from":        fromSnap,
		"to":          toSnap,
		"lines":       lines,
		"addedLines":  added,
		"removedLines": removed,
		"rollbackSql": rollbackSQL,
	})
}

func (s *Server) handleDeleteSchemaSnapshot(w http.ResponseWriter, r *http.Request) {
	id := strings.TrimSpace(r.PathValue("id"))
	all := s.loadSchemaSnapshots(r.Context())
	next := make([]SchemaSnapshot, 0, len(all))
	for _, snap := range all {
		if snap.ID != id {
			next = append(next, snap)
		}
	}
	if err := s.saveSchemaSnapshots(r.Context(), next); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true})
}
