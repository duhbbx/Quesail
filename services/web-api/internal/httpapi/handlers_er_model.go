package httpapi

import (
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

type qmodelColumn struct {
	Name       string `json:"name"`
	Type       string `json:"type"`
	Nullable   bool   `json:"nullable"`
	PrimaryKey bool   `json:"primaryKey"`
	Comment    string `json:"comment,omitempty"`
}

type qmodelForeignKey struct {
	Name      string `json:"name"`
	Column    string `json:"column"`
	RefSchema string `json:"refSchema,omitempty"`
	RefTable  string `json:"refTable"`
	RefColumn string `json:"refColumn"`
}

type qmodelTable struct {
	Schema      string             `json:"schema,omitempty"`
	Name        string             `json:"name"`
	Comment     string             `json:"comment,omitempty"`
	Columns     []qmodelColumn     `json:"columns"`
	ForeignKeys []qmodelForeignKey `json:"foreignKeys,omitempty"`
	PosX        float64            `json:"posX,omitempty"`
	PosY        float64            `json:"posY,omitempty"`
}

type qmodelDocument struct {
	Format      string        `json:"format"` // quesail.qmodel.v1
	ModelName   string        `json:"modelName"`
	DriverKey   string        `json:"driverKey"`
	Database    string        `json:"database,omitempty"`
	Schema      string        `json:"schema,omitempty"`
	VersionNo   int           `json:"versionNo,omitempty"`
	Description string        `json:"description,omitempty"`
	Tables      []qmodelTable `json:"tables"`
}

type erStructureDiffItem struct {
	Object        string `json:"object"`
	ChangeKind    string `json:"changeKind"` // table_added | table_removed | column_added | column_removed | column_type | fk_added | fk_removed
	Property      string `json:"property"`
	ModelValue    string `json:"modelValue"`
	BaselineValue string `json:"baselineValue"`
}

func (s *Server) registerERModelRoutes(mux *http.ServeMux) {
	mux.HandleFunc("GET /api/v1/er-models", s.rbac.Middleware("query:read", s.handleListERModels))
	mux.HandleFunc("POST /api/v1/er-models", s.rbac.Middleware("query:read", s.handleSaveERModel))
	mux.HandleFunc("GET /api/v1/er-models/{modelId}", s.rbac.Middleware("query:read", s.handleGetERModel))
	mux.HandleFunc("DELETE /api/v1/er-models/{modelId}", s.rbac.Middleware("query:read", s.handleDeleteERModel))
	mux.HandleFunc("GET /api/v1/er-models/{modelId}/snapshots", s.rbac.Middleware("query:read", s.handleListERModelSnapshots))
	mux.HandleFunc("POST /api/v1/er-models/import", s.rbac.Middleware("query:read", s.handleImportERModel))
	mux.HandleFunc("GET /api/v1/er-models/{modelId}/export", s.rbac.Middleware("query:read", s.handleExportERModel))
	mux.HandleFunc("POST /api/v1/er-models/diff", s.rbac.Middleware("query:read", s.handleDiffERModels))
}

func (s *Server) handleListERModels(w http.ResponseWriter, r *http.Request) {
	items, err := s.store.ListERModelProjects(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleGetERModel(w http.ResponseWriter, r *http.Request) {
	proj, err := s.store.GetERModelProject(r.Context(), r.PathValue("modelId"))
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "ER 模型工程不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"model": proj})
}

func (s *Server) handleSaveERModel(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req struct {
		ID           string          `json:"id"`
		ModelName    string          `json:"modelName"`
		DriverKey    string          `json:"driverKey"`
		DatabaseName string          `json:"databaseName"`
		SchemaName   string          `json:"schemaName"`
		Description  string          `json:"description"`
		Note         string          `json:"note"`
		ModelJSON    json.RawMessage `json:"modelJson"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.ModelName) == "" {
		writeError(w, http.StatusBadRequest, "missing_name", "请填写 ER 模型工程名称")
		return
	}
	if strings.TrimSpace(req.DriverKey) == "" {
		req.DriverKey = "postgresql"
	}
	saved, err := s.store.SaveERModelProject(r.Context(), db.ERModelProject{
		ID:           req.ID,
		ModelName:    strings.TrimSpace(req.ModelName),
		DriverKey:    strings.TrimSpace(req.DriverKey),
		DatabaseName: strings.TrimSpace(req.DatabaseName),
		SchemaName:   strings.TrimSpace(req.SchemaName),
		Description:  strings.TrimSpace(req.Description),
		ModelJSON:    req.ModelJSON,
		CreatedBy:    actor.User.Username,
	}, req.Note)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "er_model", "save_project", "low", clientIP(r), map[string]any{
		"modelId": saved.ID, "modelName": saved.ModelName, "versionNo": saved.VersionNo,
	})
	writeJSON(w, http.StatusCreated, map[string]any{"model": saved})
}

func (s *Server) handleDeleteERModel(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	id := r.PathValue("modelId")
	if err := s.store.DeleteERModelProject(r.Context(), id); err != nil {
		writeError(w, http.StatusInternalServerError, "delete_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "er_model", "delete_project", "medium", clientIP(r), map[string]any{"modelId": id})
	writeJSON(w, http.StatusOK, map[string]any{"ok": true})
}

func (s *Server) handleListERModelSnapshots(w http.ResponseWriter, r *http.Request) {
	snaps, err := s.store.ListERModelSnapshots(r.Context(), r.PathValue("modelId"))
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": snaps})
}

func (s *Server) handleImportERModel(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var doc qmodelDocument
	if err := decodeJSON(r, &doc); err != nil {
		writeError(w, http.StatusBadRequest, "bad_qmodel", "解析 .qmodel 文件失败: "+err.Error())
		return
	}
	if strings.TrimSpace(doc.ModelName) == "" {
		doc.ModelName = "导入 ER 模型"
	}
	if strings.TrimSpace(doc.DriverKey) == "" {
		doc.DriverKey = "postgresql"
	}
	raw, _ := json.Marshal(map[string]any{"tables": doc.Tables})
	saved, err := s.store.SaveERModelProject(r.Context(), db.ERModelProject{
		ModelName:    doc.ModelName,
		DriverKey:    doc.DriverKey,
		DatabaseName: doc.Database,
		SchemaName:   doc.Schema,
		Description:  doc.Description,
		ModelJSON:    raw,
		CreatedBy:    actor.User.Username,
	}, "导入 .qmodel 工程")
	if err != nil {
		writeError(w, http.StatusInternalServerError, "import_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusCreated, map[string]any{"model": saved})
}

func (s *Server) handleExportERModel(w http.ResponseWriter, r *http.Request) {
	proj, err := s.store.GetERModelProject(r.Context(), r.PathValue("modelId"))
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "ER 模型工程不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	var body struct {
		Tables []qmodelTable `json:"tables"`
	}
	_ = json.Unmarshal(proj.ModelJSON, &body)
	doc := qmodelDocument{
		Format:      "quesail.qmodel.v1",
		ModelName:   proj.ModelName,
		DriverKey:   proj.DriverKey,
		Database:    proj.DatabaseName,
		Schema:      proj.SchemaName,
		VersionNo:   proj.VersionNo,
		Description: proj.Description,
		Tables:      body.Tables,
	}
	raw, _ := json.MarshalIndent(doc, "", "  ")
	safeName := strings.ReplaceAll(proj.ModelName, `"`, "")
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.Header().Set("Content-Disposition", fmt.Sprintf(`attachment; filename="%s.qmodel"`, firstString(safeName, "model")))
	_, _ = w.Write(raw)
}

func parseTablesFromModelJSON(raw json.RawMessage) []qmodelTable {
	var wrap struct {
		Tables []qmodelTable `json:"tables"`
	}
	if json.Unmarshal(raw, &wrap) == nil && len(wrap.Tables) > 0 {
		return wrap.Tables
	}
	var direct []qmodelTable
	if json.Unmarshal(raw, &direct) == nil {
		return direct
	}
	return nil
}

func diffQModelTables(modelTables, baseTables []qmodelTable) (diffs []erStructureDiffItem, ddlLines []string) {
	baseMap := make(map[string]qmodelTable, len(baseTables))
	for _, t := range baseTables {
		baseMap[strings.ToLower(t.Name)] = t
	}
	modelMap := make(map[string]qmodelTable, len(modelTables))
	for _, mt := range modelTables {
		key := strings.ToLower(mt.Name)
		modelMap[key] = mt
		bt, exists := baseMap[key]
		if !exists {
			diffs = append(diffs, erStructureDiffItem{
				Object: mt.Name, ChangeKind: "table_added", Property: "table", ModelValue: "present", BaselineValue: "missing",
			})
			var colDefs []string
			var pks []string
			for _, col := range mt.Columns {
				nn := ""
				if !col.Nullable {
					nn = " NOT NULL"
				}
				colDefs = append(colDefs, fmt.Sprintf("  %s %s%s", col.Name, firstString(col.Type, "VARCHAR(255)"), nn))
				if col.PrimaryKey {
					pks = append(pks, col.Name)
				}
			}
			if len(pks) > 0 {
				colDefs = append(colDefs, fmt.Sprintf("  PRIMARY KEY (%s)", strings.Join(pks, ", ")))
			}
			tblName := mt.Name
			if mt.Schema != "" {
				tblName = mt.Schema + "." + mt.Name
			}
			ddlLines = append(ddlLines, fmt.Sprintf("CREATE TABLE %s (\n%s\n);", tblName, strings.Join(colDefs, ",\n")))
			continue
		}
		bCols := make(map[string]qmodelColumn, len(bt.Columns))
		for _, bc := range bt.Columns {
			bCols[strings.ToLower(bc.Name)] = bc
		}
		mCols := make(map[string]qmodelColumn, len(mt.Columns))
		for _, mc := range mt.Columns {
			mCols[strings.ToLower(mc.Name)] = mc
			bc, ok := bCols[strings.ToLower(mc.Name)]
			if !ok {
				diffs = append(diffs, erStructureDiffItem{
					Object: mt.Name + "." + mc.Name, ChangeKind: "column_added", Property: "column", ModelValue: mc.Type, BaselineValue: "missing",
				})
				ddlLines = append(ddlLines, fmt.Sprintf("ALTER TABLE %s ADD COLUMN %s %s;", mt.Name, mc.Name, firstString(mc.Type, "VARCHAR(255)")))
			} else if !strings.EqualFold(strings.TrimSpace(mc.Type), strings.TrimSpace(bc.Type)) {
				diffs = append(diffs, erStructureDiffItem{
					Object: mt.Name + "." + mc.Name, ChangeKind: "column_type", Property: "type", ModelValue: mc.Type, BaselineValue: bc.Type,
				})
				ddlLines = append(ddlLines, fmt.Sprintf("-- 类型变更: ALTER TABLE %s MODIFY/ALTER %s -> %s (原: %s)", mt.Name, mc.Name, mc.Type, bc.Type))
			}
		}
		for _, bc := range bt.Columns {
			if _, ok := mCols[strings.ToLower(bc.Name)]; !ok {
				diffs = append(diffs, erStructureDiffItem{
					Object: mt.Name + "." + bc.Name, ChangeKind: "column_removed", Property: "column", ModelValue: "missing", BaselineValue: bc.Type,
				})
				ddlLines = append(ddlLines, fmt.Sprintf("-- 模型已移除列: ALTER TABLE %s DROP COLUMN %s;", mt.Name, bc.Name))
			}
		}
	}
	for _, bt := range baseTables {
		if _, ok := modelMap[strings.ToLower(bt.Name)]; !ok {
			diffs = append(diffs, erStructureDiffItem{
				Object: bt.Name, ChangeKind: "table_removed", Property: "table", ModelValue: "missing", BaselineValue: "present",
			})
			ddlLines = append(ddlLines, fmt.Sprintf("-- 模型已移除表: DROP TABLE IF EXISTS %s;", bt.Name))
		}
	}
	return diffs, ddlLines
}

func (s *Server) handleDiffERModels(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Mode             string          `json:"mode"` // model_vs_model | model_vs_live
		ModelID          string          `json:"modelId"`
		SourceDriver     string          `json:"sourceDriver"`
		TargetDriver     string          `json:"targetDriver"`
		ModelJSON        json.RawMessage `json:"modelJson"`
		BaselineModelRaw json.RawMessage `json:"baselineModelJson"`
		TargetAssetID    string          `json:"targetAssetId"`
		TargetDatabase   string          `json:"targetDatabase"`
		TargetSchema     string          `json:"targetSchema"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	srcDriver := firstString(req.SourceDriver, "postgresql")
	var modelTables []qmodelTable
	if len(req.ModelJSON) > 0 {
		modelTables = parseTablesFromModelJSON(req.ModelJSON)
	} else if req.ModelID != "" {
		proj, err := s.store.GetERModelProject(r.Context(), req.ModelID)
		if err != nil {
			writeError(w, http.StatusNotFound, "model_not_found", "未找到源 ER 模型工程")
			return
		}
		srcDriver = firstString(req.SourceDriver, proj.DriverKey)
		modelTables = parseTablesFromModelJSON(proj.ModelJSON)
	}

	var baseTables []qmodelTable
	tgtDriver := firstString(req.TargetDriver, srcDriver)
	if req.Mode == "model_vs_live" && req.TargetAssetID != "" {
		asset, ok := s.loadAuthorizedAsset(w, r, req.TargetAssetID, req.TargetDatabase, "")
		if !ok {
			return
		}
		tgtDriver = firstString(req.TargetDriver, asset.DriverKey)
		prof, err := s.inspection.BuildWorkerProfile(asset)
		if err != nil {
			writeError(w, http.StatusInternalServerError, "profile_error", err.Error())
			return
		}
		dbName := firstString(req.TargetDatabase, asset.DBName)
		schemaRes, err := s.worker.Schema(r.Context(), worker.SchemaParams{
			RequestID: db.NewUUIDv7(), Profile: prof, Database: dbName,
		})
		if err != nil {
			writeError(w, http.StatusBadGateway, "worker_error", err.Error())
			return
		}
		for idx, tbl := range schemaRes.Tables {
			if idx >= 80 {
				break
			}
			if req.TargetSchema != "" && tbl.Schema != "" && !strings.EqualFold(tbl.Schema, req.TargetSchema) {
				continue
			}
			qt := qmodelTable{Schema: tbl.Schema, Name: tbl.Name}
			for _, col := range tbl.Columns {
				qt.Columns = append(qt.Columns, qmodelColumn{
					Name: col.Name, Type: col.Type, PrimaryKey: col.PrimaryKey, Nullable: col.Nullable,
				})
			}
			baseTables = append(baseTables, qt)
		}
	} else {
		baseTables = parseTablesFromModelJSON(req.BaselineModelRaw)
	}

	diffs, ddlLines := diffQModelTables(modelTables, baseTables)
	migrationSQL := strings.Join(ddlLines, "\n")
	if migrationSQL != "" && !strings.EqualFold(srcDriver, tgtDriver) {
		if conv, err := s.worker.ConvertSQL(r.Context(), worker.ConvertSQLParams{
			SourceDriver: srcDriver, TargetDriver: tgtDriver, SQL: migrationSQL,
		}); err == nil && strings.TrimSpace(conv.ConvertedSQL) != "" {
			migrationSQL = conv.ConvertedSQL
		}
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"sourceDriver": srcDriver,
		"targetDriver": tgtDriver,
		"diffCount":    len(diffs),
		"diffs":        diffs,
		"migrationSql": migrationSQL,
	})
}
