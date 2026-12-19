package httpapi

import (
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"net/http"
	"sort"
	"strings"
	"sync"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

const (
	queryLibraryMetaSettingKey = "quesail_query_library_meta_v1"
	readOnlySharesSettingKey   = "quesail_read_only_shares_v1"
	maxQueryRevisionsPerItem   = 30
	maxStoredReadOnlyShares    = 200
	maxSharePayloadBytes       = 512 * 1024
)

var queryPortalMu sync.Mutex

// QueryParamSpec describes one user-facing parameter form control for a saved query template.
type QueryParamSpec struct {
	Name         string   `json:"name"`
	Label        string   `json:"label"`
	Type         string   `json:"type"` // text | number | date | select
	Required     bool     `json:"required,omitempty"`
	DefaultValue string   `json:"defaultValue,omitempty"`
	Options      []string `json:"options,omitempty"`
}

// QueryRevisionRecord stores one immutable SQL revision snapshot.
type QueryRevisionRecord struct {
	Version   int    `json:"version"`
	SQL       string `json:"sql"`
	UpdatedBy string `json:"updatedBy"`
	UpdatedMs int64  `json:"updatedMs"`
	Note      string `json:"note,omitempty"`
}

// QueryLibraryMeta holds folder path, parameter specs, and revision history for a saved query.
type QueryLibraryMeta struct {
	QueryID    string                `json:"queryId"`
	Folder     string                `json:"folder,omitempty"`
	ParamSpecs []QueryParamSpec      `json:"paramSpecs,omitempty"`
	Revisions  []QueryRevisionRecord `json:"revisions,omitempty"`
	UpdatedMs  int64                 `json:"updatedMs"`
}

// ReadOnlyShareRecord is a controlled read-only snapshot share with expiry & watermark metadata.
type ReadOnlyShareRecord struct {
	ID            string          `json:"id"`
	Kind          string          `json:"kind"` // query_result | inspection_report | er_diagram
	Title         string          `json:"title"`
	AssetName     string          `json:"assetName,omitempty"`
	EnvTier       string          `json:"envTier,omitempty"`
	WatermarkText string          `json:"watermarkText,omitempty"`
	CreatedBy     string          `json:"createdBy"`
	CreatedByID   string          `json:"createdById"`
	CreatedMs     int64           `json:"createdMs"`
	ExpiresMs     int64           `json:"expiresMs"`
	Revoked       bool            `json:"revoked,omitempty"`
	Payload       json.RawMessage `json:"payload,omitempty"`
}

func (s *Server) registerQueryPortalRoutes(mux *http.ServeMux) {
	mux.HandleFunc("GET /api/v1/query-library/meta", s.rbac.Middleware("query:read", s.handleListQueryLibraryMeta))
	mux.HandleFunc("PUT /api/v1/query-library/{queryId}/meta", s.rbac.Middleware("query:read", s.handleSaveQueryLibraryMeta))
	mux.HandleFunc("POST /api/v1/shares", s.rbac.Middleware("query:read", s.handleCreateReadOnlyShare))
	mux.HandleFunc("GET /api/v1/shares", s.rbac.Middleware("query:read", s.handleListReadOnlyShares))
	mux.HandleFunc("GET /api/v1/shares/{shareId}", s.rbac.Middleware("", s.handleGetReadOnlyShare))
	mux.HandleFunc("DELETE /api/v1/shares/{shareId}", s.rbac.Middleware("query:read", s.handleRevokeReadOnlyShare))
}

func normalizeFolderPath(raw string) string {
	parts := strings.Split(strings.ReplaceAll(raw, "\\", "/"), "/")
	clean := make([]string, 0, len(parts))
	for _, p := range parts {
		if t := strings.TrimSpace(p); t != "" {
			clean = append(clean, t)
		}
	}
	return strings.Join(clean, "/")
}

func (s *Server) loadQueryLibraryMetaMap(r *http.Request) map[string]QueryLibraryMeta {
	out := make(map[string]QueryLibraryMeta)
	raw, err := s.store.GetSetting(r.Context(), queryLibraryMetaSettingKey)
	if err == nil && strings.TrimSpace(raw) != "" {
		_ = json.Unmarshal([]byte(raw), &out)
	}
	return out
}

func (s *Server) loadReadOnlySharesList(r *http.Request) []ReadOnlyShareRecord {
	out := make([]ReadOnlyShareRecord, 0)
	raw, err := s.store.GetSetting(r.Context(), readOnlySharesSettingKey)
	if err == nil && strings.TrimSpace(raw) != "" {
		_ = json.Unmarshal([]byte(raw), &out)
	}
	return out
}

func (s *Server) handleListQueryLibraryMeta(w http.ResponseWriter, r *http.Request) {
	queryPortalMu.Lock()
	defer queryPortalMu.Unlock()
	writeJSON(w, http.StatusOK, map[string]any{"items": s.loadQueryLibraryMetaMap(r)})
}

func (s *Server) handleSaveQueryLibraryMeta(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	queryID := strings.TrimSpace(r.PathValue("queryId"))
	if queryID == "" {
		writeError(w, http.StatusBadRequest, "bad_request", "queryId 不能为空")
		return
	}
	var req struct {
		Folder     *string          `json:"folder"`
		ParamSpecs []QueryParamSpec `json:"paramSpecs"`
		SQL        string           `json:"sql"`
		Note       string           `json:"note"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}

	queryPortalMu.Lock()
	defer queryPortalMu.Unlock()

	all := s.loadQueryLibraryMetaMap(r)
	cur := all[queryID]
	cur.QueryID = queryID
	if req.Folder != nil {
		cur.Folder = normalizeFolderPath(*req.Folder)
	}
	if req.ParamSpecs != nil {
		sanitized := make([]QueryParamSpec, 0, len(req.ParamSpecs))
		for _, ps := range req.ParamSpecs {
			name := strings.TrimSpace(ps.Name)
			if name == "" {
				continue
			}
			t := strings.ToLower(strings.TrimSpace(ps.Type))
			if t != "number" && t != "date" && t != "select" {
				t = "text"
			}
			opts := make([]string, 0, len(ps.Options))
			for _, o := range ps.Options {
				if ot := strings.TrimSpace(o); ot != "" {
					opts = append(opts, ot)
				}
			}
			sanitized = append(sanitized, QueryParamSpec{
				Name:         name,
				Label:        firstString(strings.TrimSpace(ps.Label), name),
				Type:         t,
				Required:     ps.Required,
				DefaultValue: ps.DefaultValue,
				Options:      opts,
			})
		}
		cur.ParamSpecs = sanitized
	}

	now := time.Now().UnixMilli()
	if strings.TrimSpace(req.SQL) != "" {
		lastSQL := ""
		nextVer := 1
		if n := len(cur.Revisions); n > 0 {
			lastSQL = cur.Revisions[n-1].SQL
			nextVer = cur.Revisions[n-1].Version + 1
		}
		if req.SQL != lastSQL {
			username := "user"
			if actor != nil && actor.User.Username != "" {
				username = actor.User.Username
			}
			cur.Revisions = append(cur.Revisions, QueryRevisionRecord{
				Version:   nextVer,
				SQL:       req.SQL,
				UpdatedBy: username,
				UpdatedMs: now,
				Note:      truncateStr(strings.TrimSpace(req.Note), 120),
			})
			if len(cur.Revisions) > maxQueryRevisionsPerItem {
				cur.Revisions = cur.Revisions[len(cur.Revisions)-maxQueryRevisionsPerItem:]
			}
		}
	}
	cur.UpdatedMs = now
	all[queryID] = cur
	b, _ := json.Marshal(all)
	if err := s.store.SetSetting(r.Context(), queryLibraryMetaSettingKey, string(b)); err != nil {
		writeError(w, http.StatusInternalServerError, "store_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"item": cur})
}

func makeShareID() string {
	var raw [8]byte
	_, _ = rand.Read(raw[:])
	return "shr_" + hex.EncodeToString(raw[:])
}

func isAdminPrincipal(p *rbac.Principal) bool {
	if p == nil {
		return false
	}
	return p.HasCapability("settings:manage") || p.HasCapability("policies:manage")
}

func (s *Server) handleCreateReadOnlyShare(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	var req struct {
		Kind          string          `json:"kind"`
		Title         string          `json:"title"`
		AssetName     string          `json:"assetName"`
		EnvTier       string          `json:"envTier"`
		WatermarkText string          `json:"watermarkText"`
		TTLHours      int             `json:"ttlHours"`
		Payload       json.RawMessage `json:"payload"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if len(req.Payload) == 0 || string(req.Payload) == "null" {
		writeError(w, http.StatusBadRequest, "bad_request", "分享快照内容不能为空")
		return
	}
	if len(req.Payload) > maxSharePayloadBytes {
		writeError(w, http.StatusRequestEntityTooLarge, "payload_too_large", "分享快照体积超过 512KB 上限，请减少结果行数后重试")
		return
	}
	kind := strings.ToLower(strings.TrimSpace(req.Kind))
	if kind != "inspection_report" && kind != "er_diagram" {
		kind = "query_result"
	}
	ttlHours := req.TTLHours
	if ttlHours <= 0 {
		ttlHours = 24
	}
	if ttlHours > 168 {
		ttlHours = 168
	}
	now := time.Now().UnixMilli()
	rec := ReadOnlyShareRecord{
		ID:            makeShareID(),
		Kind:          kind,
		Title:         firstString(truncateStr(strings.TrimSpace(req.Title), 120), "只读查询快照"),
		AssetName:     truncateStr(strings.TrimSpace(req.AssetName), 80),
		EnvTier:       strings.TrimSpace(req.EnvTier),
		WatermarkText: truncateStr(strings.TrimSpace(req.WatermarkText), 80),
		CreatedBy:     actor.User.Username,
		CreatedByID:   actor.User.ID,
		CreatedMs:     now,
		ExpiresMs:     now + int64(ttlHours)*3600*1000,
		Payload:       req.Payload,
	}

	queryPortalMu.Lock()
	list := s.loadReadOnlySharesList(r)
	list = append([]ReadOnlyShareRecord{rec}, list...)
	if len(list) > maxStoredReadOnlyShares {
		list = list[:maxStoredReadOnlyShares]
	}
	b, _ := json.Marshal(list)
	err := s.store.SetSetting(r.Context(), readOnlySharesSettingKey, string(b))
	queryPortalMu.Unlock()
	if err != nil {
		writeError(w, http.StatusInternalServerError, "store_error", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", rec.EnvTier, "share", "share_create", "low", clientIP(r), map[string]any{
		"shareId":  rec.ID,
		"kind":     rec.Kind,
		"ttlHours": ttlHours,
		"title":    rec.Title,
	})
	writeJSON(w, http.StatusCreated, map[string]any{
		"share":     rec,
		"sharePath": "/share/" + rec.ID,
	})
}

func (s *Server) handleListReadOnlyShares(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	admin := isAdminPrincipal(actor)
	queryPortalMu.Lock()
	list := s.loadReadOnlySharesList(r)
	queryPortalMu.Unlock()

	items := make([]ReadOnlyShareRecord, 0, len(list))
	for _, rec := range list {
		if !admin && rec.CreatedByID != actor.User.ID {
			continue
		}
		summary := rec
		summary.Payload = nil
		items = append(items, summary)
	}
	sort.SliceStable(items, func(i, j int) bool {
		return items[i].CreatedMs > items[j].CreatedMs
	})
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleGetReadOnlyShare(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	shareID := strings.TrimSpace(r.PathValue("shareId"))
	queryPortalMu.Lock()
	list := s.loadReadOnlySharesList(r)
	queryPortalMu.Unlock()

	for _, rec := range list {
		if rec.ID != shareID {
			continue
		}
		if rec.Revoked {
			writeError(w, http.StatusGone, "share_revoked", "该只读分享链接已被创建者或管理员撤销")
			return
		}
		if time.Now().UnixMilli() >= rec.ExpiresMs {
			writeError(w, http.StatusGone, "share_expired", "该只读分享链接已过期")
			return
		}
		_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", rec.EnvTier, "share", "share_view", "low", clientIP(r), map[string]any{
			"shareId": rec.ID,
			"kind":    rec.Kind,
		})
		writeJSON(w, http.StatusOK, map[string]any{
			"share":  rec,
			"viewer": actor.User.Username,
		})
		return
	}
	writeError(w, http.StatusNotFound, "share_not_found", "未找到对应的只读分享快照")
}

func (s *Server) handleRevokeReadOnlyShare(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	shareID := strings.TrimSpace(r.PathValue("shareId"))
	admin := isAdminPrincipal(actor)

	queryPortalMu.Lock()
	list := s.loadReadOnlySharesList(r)
	found := false
	forbidden := false
	for i := range list {
		if list[i].ID == shareID {
			if !admin && list[i].CreatedByID != actor.User.ID {
				forbidden = true
				break
			}
			list[i].Revoked = true
			found = true
			break
		}
	}
	if found {
		b, _ := json.Marshal(list)
		_ = s.store.SetSetting(r.Context(), readOnlySharesSettingKey, string(b))
	}
	queryPortalMu.Unlock()

	if forbidden {
		writeError(w, http.StatusForbidden, "forbidden", "仅创建者或管理员可撤销该分享链接")
		return
	}
	if !found {
		writeError(w, http.StatusNotFound, "share_not_found", "未找到对应的只读分享快照")
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "share", "share_revoke", "low", clientIP(r), map[string]any{
		"shareId": shareID,
	})
	writeJSON(w, http.StatusOK, map[string]any{"revoked": true, "shareId": shareID})
}
