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
)

const dataCatalogWikiSettingKey = "data_catalog_wiki_v1"

// CatalogWikiEntry captures business semantics, ownership, sensitivity, and sample SQL for a DB/table/column.
type CatalogWikiEntry struct {
	ID           string   `json:"id"`
	AssetID      string   `json:"assetId"`
	AssetName    string   `json:"assetName,omitempty"`
	Database     string   `json:"database,omitempty"`
	Schema       string   `json:"schema,omitempty"`
	TableName    string   `json:"tableName"`
	ColumnName   string   `json:"columnName,omitempty"`
	BusinessName string   `json:"businessName"`
	Description  string   `json:"description,omitempty"`
	Owner        string   `json:"owner,omitempty"`
	Sensitivity  string   `json:"sensitivity"` // P1 | P2 | P3 | P4
	Tags         []string `json:"tags"`
	SampleSQL    string   `json:"sampleSql,omitempty"`
	UpdatedBy    string   `json:"updatedBy,omitempty"`
	UpdatedMs    int64    `json:"updatedMs"`
}

func (s *Server) registerDataCatalogRoutes(mux *http.ServeMux) {
	mux.HandleFunc("GET /api/v1/catalog/wiki", s.rbac.Middleware("query:read", s.handleListCatalogWiki))
	mux.HandleFunc("POST /api/v1/catalog/wiki", s.rbac.Middleware("query:read", s.handleSaveCatalogWiki))
	mux.HandleFunc("DELETE /api/v1/catalog/wiki/{id}", s.rbac.Middleware("query:read", s.handleDeleteCatalogWiki))
	mux.HandleFunc("GET /api/v1/catalog/wiki/search", s.rbac.Middleware("query:read", s.handleSearchCatalogWiki))
}

func (s *Server) loadCatalogWiki(ctx context.Context) []CatalogWikiEntry {
	if s.store == nil {
		return []CatalogWikiEntry{}
	}
	raw, err := s.store.GetSetting(ctx, dataCatalogWikiSettingKey)
	if err != nil || strings.TrimSpace(raw) == "" {
		return []CatalogWikiEntry{}
	}
	var out []CatalogWikiEntry
	if err := json.Unmarshal([]byte(raw), &out); err != nil {
		return []CatalogWikiEntry{}
	}
	return out
}

func (s *Server) saveCatalogWiki(ctx context.Context, list []CatalogWikiEntry) error {
	raw, err := json.Marshal(list)
	if err != nil {
		return err
	}
	return s.store.SetSetting(ctx, dataCatalogWikiSettingKey, string(raw))
}

func buildWikiSuggestedSQL(e CatalogWikiEntry) string {
	if strings.TrimSpace(e.SampleSQL) != "" {
		return e.SampleSQL
	}
	target := e.TableName
	if strings.TrimSpace(e.Schema) != "" {
		target = e.Schema + "." + e.TableName
	}
	cols := "*"
	if strings.TrimSpace(e.ColumnName) != "" {
		cols = e.ColumnName
	}
	return fmt.Sprintf("SELECT %s FROM %s LIMIT 100;", cols, target)
}

func matchWikiEntry(e CatalogWikiEntry, qLow string) int {
	if qLow == "" {
		return 1
	}
	score := 0
	if strings.Contains(strings.ToLower(e.BusinessName), qLow) {
		score += 5
	}
	if strings.Contains(strings.ToLower(e.ColumnName), qLow) {
		score += 4
	}
	if strings.Contains(strings.ToLower(e.TableName), qLow) {
		score += 4
	}
	if strings.Contains(strings.ToLower(e.Description), qLow) {
		score += 2
	}
	if strings.Contains(strings.ToLower(e.Owner), qLow) {
		score += 2
	}
	for _, tg := range e.Tags {
		if strings.Contains(strings.ToLower(tg), qLow) {
			score += 3
		}
	}
	return score
}

func (s *Server) handleListCatalogWiki(w http.ResponseWriter, r *http.Request) {
	qLow := strings.ToLower(strings.TrimSpace(r.URL.Query().Get("q")))
	assetFilter := strings.TrimSpace(r.URL.Query().Get("assetId"))
	sensFilter := strings.ToUpper(strings.TrimSpace(r.URL.Query().Get("sensitivity")))
	ownerFilter := strings.ToLower(strings.TrimSpace(r.URL.Query().Get("owner")))

	failingMap := s.dqcFailingTables(r.Context())
	all := s.loadCatalogWiki(r.Context())

	type enrichedWiki struct {
		CatalogWikiEntry
		SuggestedSQL     string `json:"suggestedSql"`
		DQCStatus        string `json:"dqcStatus"` // none | ok | failing
		FailingRuleCount int    `json:"failingRuleCount"`
	}
	out := make([]enrichedWiki, 0, len(all))
	for _, e := range all {
		if assetFilter != "" && e.AssetID != assetFilter {
			continue
		}
		if sensFilter != "" && strings.ToUpper(e.Sensitivity) != sensFilter {
			continue
		}
		if ownerFilter != "" && !strings.Contains(strings.ToLower(e.Owner), ownerFilter) {
			continue
		}
		if matchWikiEntry(e, qLow) == 0 {
			continue
		}
		tblKey := strings.ToLower(e.AssetID + ":" + e.TableName)
		cnt := failingMap[tblKey]
		st := "none"
		if cnt > 0 {
			st = "failing"
		}
		out = append(out, enrichedWiki{
			CatalogWikiEntry: e,
			SuggestedSQL:     buildWikiSuggestedSQL(e),
			DQCStatus:        st,
			FailingRuleCount: cnt,
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": out})
}

func (s *Server) handleSaveCatalogWiki(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req CatalogWikiEntry
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	req.TableName = strings.TrimSpace(req.TableName)
	req.BusinessName = strings.TrimSpace(req.BusinessName)
	if req.TableName == "" || req.BusinessName == "" {
		writeError(w, http.StatusBadRequest, "bad_request", "物理表名与业务中文名均为必填")
		return
	}
	if req.Sensitivity != "P1" && req.Sensitivity != "P2" && req.Sensitivity != "P3" && req.Sensitivity != "P4" {
		req.Sensitivity = "P2"
	}
	if req.Tags == nil {
		req.Tags = []string{}
	}
	if p != nil {
		req.UpdatedBy = firstString(p.User.DisplayName, p.User.Username)
		if req.Owner == "" {
			req.Owner = req.UpdatedBy
		}
	}
	req.UpdatedMs = time.Now().UnixMilli()

	all := s.loadCatalogWiki(r.Context())
	updated := false
	for i := range all {
		if req.ID != "" && all[i].ID == req.ID {
			all[i] = req
			updated = true
			break
		}
	}
	if !updated {
		req.ID = db.NewUUIDv7()
		all = append([]CatalogWikiEntry{req}, all...)
	}
	if len(all) > 1000 {
		all = all[:1000]
	}
	if err := s.saveCatalogWiki(r.Context(), all); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"item": req})
}

func (s *Server) handleDeleteCatalogWiki(w http.ResponseWriter, r *http.Request) {
	id := strings.TrimSpace(r.PathValue("id"))
	all := s.loadCatalogWiki(r.Context())
	next := make([]CatalogWikiEntry, 0, len(all))
	for _, e := range all {
		if e.ID != id {
			next = append(next, e)
		}
	}
	if err := s.saveCatalogWiki(r.Context(), next); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true})
}

func (s *Server) handleSearchCatalogWiki(w http.ResponseWriter, r *http.Request) {
	qLow := strings.ToLower(strings.TrimSpace(r.URL.Query().Get("q")))
	failingMap := s.dqcFailingTables(r.Context())
	all := s.loadCatalogWiki(r.Context())
	type searchHit struct {
		ID           string `json:"id"`
		AssetID      string `json:"assetId"`
		AssetName    string `json:"assetName,omitempty"`
		Database     string `json:"database,omitempty"`
		Schema       string `json:"schema,omitempty"`
		TableName    string `json:"tableName"`
		ColumnName   string `json:"columnName,omitempty"`
		BusinessName string `json:"businessName"`
		Description  string `json:"description,omitempty"`
		Sensitivity  string `json:"sensitivity"`
		SuggestedSQL string `json:"suggestedSql"`
		DQCStatus    string `json:"dqcStatus"`
		Score        int    `json:"score"`
	}
	hits := make([]searchHit, 0, 16)
	for _, e := range all {
		sc := matchWikiEntry(e, qLow)
		if sc == 0 {
			continue
		}
		cnt := failingMap[strings.ToLower(e.AssetID+":"+e.TableName)]
		st := "none"
		if cnt > 0 {
			st = "failing"
		}
		hits = append(hits, searchHit{
			ID:           e.ID,
			AssetID:      e.AssetID,
			AssetName:    e.AssetName,
			Database:     e.Database,
			Schema:       e.Schema,
			TableName:    e.TableName,
			ColumnName:   e.ColumnName,
			BusinessName: e.BusinessName,
			Description:  e.Description,
			Sensitivity:  e.Sensitivity,
			SuggestedSQL: buildWikiSuggestedSQL(e),
			DQCStatus:    st,
			Score:        sc,
		})
		if len(hits) >= 20 {
			break
		}
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": hits})
}
