package httpapi

import (
	"context"
	"encoding/json"
	"net/http"
	"strings"
	"sync"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/sqlkernel"
)

const (
	sqlRewritePacksSettingKey     = "sql_rewrite_packs_v1"
	sqlDialectManifestsSettingKey = "sql_dialect_manifests_v1"
)

// TeamRewritePack stores a shared declarative SQL rewrite rule pack JSON.
type TeamRewritePack struct {
	ID            string `json:"id"`
	Name          string `json:"name"`
	SourceDialect string `json:"sourceDialect"`
	TargetDialect string `json:"targetDialect"`
	Content       string `json:"content"`
	UpdatedAt     string `json:"updatedAt,omitempty"`
	UpdatedBy     string `json:"updatedBy,omitempty"`
}

// SavedDialectManifest stores a registered JSON dialect manifest record.
type SavedDialectManifest struct {
	ID          string `json:"id"`
	DisplayName string `json:"displayName"`
	BaseDialect string `json:"baseDialect"`
	Manifest    string `json:"manifest"`
	Registered  bool   `json:"registered"`
	UpdatedAt   string `json:"updatedAt,omitempty"`
	UpdatedBy   string `json:"updatedBy,omitempty"`
}

var (
	dslMemMu           sync.RWMutex
	rewritePackMem     []TeamRewritePack
	dialectManifestMem []SavedDialectManifest
)

func (s *Server) loadRewritePacks(ctx context.Context) []TeamRewritePack {
	if s.store != nil {
		if raw, err := s.store.GetSetting(ctx, sqlRewritePacksSettingKey); err == nil && strings.TrimSpace(raw) != "" {
			var list []TeamRewritePack
			if json.Unmarshal([]byte(raw), &list) == nil {
				return list
			}
		}
		return []TeamRewritePack{}
	}
	dslMemMu.RLock()
	defer dslMemMu.RUnlock()
	out := make([]TeamRewritePack, len(rewritePackMem))
	copy(out, rewritePackMem)
	return out
}

func (s *Server) saveRewritePacks(ctx context.Context, list []TeamRewritePack) error {
	if s.store != nil {
		b, err := json.Marshal(list)
		if err != nil {
			return err
		}
		return s.store.SetSetting(ctx, sqlRewritePacksSettingKey, string(b))
	}
	dslMemMu.Lock()
	rewritePackMem = append([]TeamRewritePack(nil), list...)
	dslMemMu.Unlock()
	return nil
}

func (s *Server) loadDialectManifests(ctx context.Context) []SavedDialectManifest {
	if s.store != nil {
		if raw, err := s.store.GetSetting(ctx, sqlDialectManifestsSettingKey); err == nil && strings.TrimSpace(raw) != "" {
			var list []SavedDialectManifest
			if json.Unmarshal([]byte(raw), &list) == nil {
				return list
			}
		}
		return []SavedDialectManifest{}
	}
	dslMemMu.RLock()
	defer dslMemMu.RUnlock()
	out := make([]SavedDialectManifest, len(dialectManifestMem))
	copy(out, dialectManifestMem)
	return out
}

func (s *Server) saveDialectManifests(ctx context.Context, list []SavedDialectManifest) error {
	if s.store != nil {
		b, err := json.Marshal(list)
		if err != nil {
			return err
		}
		return s.store.SetSetting(ctx, sqlDialectManifestsSettingKey, string(b))
	}
	dslMemMu.Lock()
	dialectManifestMem = append([]SavedDialectManifest(nil), list...)
	dslMemMu.Unlock()
	return nil
}

func (s *Server) handleApplyRewritePack(w http.ResponseWriter, r *http.Request) {
	var req sqlkernel.ApplyRewritePackRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.SQL) == "" || strings.TrimSpace(req.RulePackJSON) == "" {
		writeError(w, http.StatusBadRequest, "bad_request", "SQL 与规则包 JSON 不能为空")
		return
	}
	req.SourceDialect = firstString(strings.TrimSpace(req.SourceDialect), "oracle")
	req.TargetDialect = firstString(strings.TrimSpace(req.TargetDialect), "postgresql")
	k := sqlkernel.Default()
	if !k.Available() {
		writeError(w, http.StatusServiceUnavailable, "sql_kernel_unavailable", sqlkernel.ErrUnavailable.Error())
		return
	}
	resp, err := k.ApplyRewritePack(req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, resp)
}

func (s *Server) handleGetRewritePacks(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{
		"packs":     s.loadRewritePacks(r.Context()),
		"available": sqlkernel.Default().Available(),
	})
}

func (s *Server) handlePutRewritePacks(w http.ResponseWriter, r *http.Request) {
	var body struct {
		Packs []TeamRewritePack `json:"packs"`
	}
	if err := decodeJSON(r, &body); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	p, _ := rbac.FromContext(r.Context())
	updatedBy := ""
	if p != nil {
		updatedBy = p.User.Username
	}
	now := time.Now().UTC().Format(time.RFC3339)
	for i := range body.Packs {
		body.Packs[i].Name = strings.TrimSpace(body.Packs[i].Name)
		body.Packs[i].UpdatedAt = now
		body.Packs[i].UpdatedBy = updatedBy
	}
	if err := s.saveRewritePacks(r.Context(), body.Packs); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "packs": body.Packs})
}

func (s *Server) handleGetDialectManifests(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{
		"manifests": s.loadDialectManifests(r.Context()),
		"available": sqlkernel.Default().Available(),
	})
}

func (s *Server) handleRegisterDialectManifest(w http.ResponseWriter, r *http.Request) {
	var body struct {
		Manifest string `json:"manifest"`
	}
	if err := decodeJSON(r, &body); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	raw := strings.TrimSpace(body.Manifest)
	if raw == "" {
		writeError(w, http.StatusBadRequest, "bad_request", "方言清单 JSON 不能为空")
		return
	}
	var meta struct {
		ID          string `json:"id"`
		DisplayName string `json:"displayName"`
		BaseDialect string `json:"baseDialect"`
	}
	_ = json.Unmarshal([]byte(raw), &meta)

	k := sqlkernel.Default()
	if !k.Available() {
		writeError(w, http.StatusServiceUnavailable, "sql_kernel_unavailable", sqlkernel.ErrUnavailable.Error())
		return
	}
	resp, err := k.RegisterDialectManifest(raw)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
		return
	}
	if !resp.OK {
		writeJSON(w, http.StatusBadRequest, resp)
		return
	}
	id := firstString(resp.ID, meta.ID)
	p, _ := rbac.FromContext(r.Context())
	updatedBy := ""
	if p != nil {
		updatedBy = p.User.Username
	}
	entry := SavedDialectManifest{
		ID:          id,
		DisplayName: firstString(meta.DisplayName, id),
		BaseDialect: firstString(meta.BaseDialect, "postgresql"),
		Manifest:    raw,
		Registered:  true,
		UpdatedAt:   time.Now().UTC().Format(time.RFC3339),
		UpdatedBy:   updatedBy,
	}
	list := s.loadDialectManifests(r.Context())
	found := false
	for i := range list {
		if list[i].ID == id {
			list[i] = entry
			found = true
			break
		}
	}
	if !found {
		list = append(list, entry)
	}
	_ = s.saveDialectManifests(r.Context(), list)
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "result": resp, "manifest": entry, "manifests": list})
}

func (s *Server) handleDeleteDialectManifest(w http.ResponseWriter, r *http.Request) {
	id := strings.TrimSpace(r.PathValue("id"))
	if id == "" {
		writeError(w, http.StatusBadRequest, "bad_request", "missing manifest id")
		return
	}
	list := s.loadDialectManifests(r.Context())
	next := make([]SavedDialectManifest, 0, len(list))
	for _, m := range list {
		if m.ID != id {
			next = append(next, m)
		}
	}
	if err := s.saveDialectManifests(r.Context(), next); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "manifests": next})
}
