package httpapi

import (
	"context"
	"encoding/json"
	"io"
	"net/http"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

// UserConnectionGroup represents a personal connection group created by a user.
type UserConnectionGroup struct {
	ID   string `json:"id"`
	Name string `json:"name"`
}

// UserConnectionLayout persists per-user connection tree grouping, ordering, and pinned connections.
type UserConnectionLayout struct {
	Groups          []UserConnectionGroup `json:"groups"`
	GroupOrder      []string              `json:"groupOrder"`
	AssetGroupMap   map[string]string     `json:"assetGroupMap"`
	GroupAssetOrder map[string][]string   `json:"groupAssetOrder"`
	SortMode        string                `json:"sortMode"` // custom | name_asc | name_desc | env | driver
	PinnedAssetIDs  []string              `json:"pinnedAssetIds"`
}

func userConnectionLayoutKey(userID string) string {
	return "user_conn_layout:" + userID
}

func defaultUserConnectionLayout() UserConnectionLayout {
	return UserConnectionLayout{
		Groups:          []UserConnectionGroup{},
		GroupOrder:      []string{},
		AssetGroupMap:   map[string]string{},
		GroupAssetOrder: map[string][]string{},
		SortMode:        "custom",
		PinnedAssetIDs:  []string{},
	}
}

func dedupeBoundedStrings(items []string, limit int) []string {
	out := make([]string, 0, len(items))
	seen := make(map[string]struct{}, len(items))
	for _, raw := range items {
		v := strings.TrimSpace(raw)
		if v == "" {
			continue
		}
		if _, ok := seen[v]; ok {
			continue
		}
		seen[v] = struct{}{}
		out = append(out, v)
		if len(out) >= limit {
			break
		}
	}
	return out
}

func sanitizeUserConnectionLayout(in *UserConnectionLayout) {
	if in == nil {
		return
	}
	switch strings.TrimSpace(in.SortMode) {
	case "custom", "name_asc", "name_desc", "env", "driver":
		in.SortMode = strings.TrimSpace(in.SortMode)
	default:
		in.SortMode = "custom"
	}

	cleanGroups := make([]UserConnectionGroup, 0, len(in.Groups))
	seenGroups := make(map[string]struct{}, len(in.Groups))
	for _, g := range in.Groups {
		id := strings.TrimSpace(g.ID)
		name := truncateRunes(strings.TrimSpace(g.Name), 64)
		if id == "" || name == "" || id == "__default__" {
			continue
		}
		if _, ok := seenGroups[id]; ok {
			continue
		}
		seenGroups[id] = struct{}{}
		cleanGroups = append(cleanGroups, UserConnectionGroup{ID: id, Name: name})
		if len(cleanGroups) >= 100 {
			break
		}
	}
	in.Groups = cleanGroups
	in.GroupOrder = dedupeBoundedStrings(in.GroupOrder, 2000)
	in.PinnedAssetIDs = dedupeBoundedStrings(in.PinnedAssetIDs, 2000)

	cleanAssetGroupMap := make(map[string]string, len(in.AssetGroupMap))
	for k, v := range in.AssetGroupMap {
		ak := strings.TrimSpace(k)
		gk := strings.TrimSpace(v)
		if ak == "" || gk == "" {
			continue
		}
		cleanAssetGroupMap[ak] = gk
		if len(cleanAssetGroupMap) >= 2000 {
			break
		}
	}
	in.AssetGroupMap = cleanAssetGroupMap

	cleanGroupAssetOrder := make(map[string][]string, len(in.GroupAssetOrder))
	for k, list := range in.GroupAssetOrder {
		gk := strings.TrimSpace(k)
		if gk == "" {
			continue
		}
		cleanGroupAssetOrder[gk] = dedupeBoundedStrings(list, 2000)
		if len(cleanGroupAssetOrder) >= 2000 {
			break
		}
	}
	in.GroupAssetOrder = cleanGroupAssetOrder
}

func (s *Server) loadUserConnectionLayout(ctx context.Context, userID string) UserConnectionLayout {
	layout := defaultUserConnectionLayout()
	if s.store == nil || strings.TrimSpace(userID) == "" {
		return layout
	}
	raw, err := s.store.GetSetting(ctx, userConnectionLayoutKey(userID))
	if err != nil || strings.TrimSpace(raw) == "" {
		return layout
	}
	_ = json.Unmarshal([]byte(raw), &layout)
	sanitizeUserConnectionLayout(&layout)
	return layout
}

func (s *Server) handleGetMyConnectionLayout(w http.ResponseWriter, r *http.Request) {
	p, ok := rbac.FromContext(r.Context())
	if !ok || p == nil {
		writeError(w, http.StatusUnauthorized, "unauthorized", "未登录或会话已失效")
		return
	}
	layout := s.loadUserConnectionLayout(r.Context(), p.User.ID)
	writeJSON(w, http.StatusOK, map[string]any{
		"layout":    layout,
		"updatedMs": time.Now().UnixMilli(),
	})
}

func (s *Server) handleSaveMyConnectionLayout(w http.ResponseWriter, r *http.Request) {
	p, ok := rbac.FromContext(r.Context())
	if !ok || p == nil {
		writeError(w, http.StatusUnauthorized, "unauthorized", "未登录或会话已失效")
		return
	}
	raw, err := io.ReadAll(io.LimitReader(r.Body, 256*1024))
	if err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	var wrapper struct {
		Layout json.RawMessage `json:"layout"`
	}
	payloadBytes := raw
	if err := json.Unmarshal(raw, &wrapper); err == nil && len(wrapper.Layout) > 0 {
		payloadBytes = wrapper.Layout
	}
	layout := defaultUserConnectionLayout()
	if err := json.Unmarshal(payloadBytes, &layout); err != nil {
		writeError(w, http.StatusBadRequest, "invalid_connection_layout", err.Error())
		return
	}
	sanitizeUserConnectionLayout(&layout)
	encoded, err := json.Marshal(layout)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "encode_failed", err.Error())
		return
	}
	if err := s.store.SetSetting(r.Context(), userConnectionLayoutKey(p.User.ID), string(encoded)); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"layout":    layout,
		"updatedMs": time.Now().UnixMilli(),
	})
}

func (s *Server) handleResetMyConnectionLayout(w http.ResponseWriter, r *http.Request) {
	p, ok := rbac.FromContext(r.Context())
	if !ok || p == nil {
		writeError(w, http.StatusUnauthorized, "unauthorized", "未登录或会话已失效")
		return
	}
	layout := defaultUserConnectionLayout()
	encoded, err := json.Marshal(layout)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "encode_failed", err.Error())
		return
	}
	if err := s.store.SetSetting(r.Context(), userConnectionLayoutKey(p.User.ID), string(encoded)); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"layout":    layout,
		"updatedMs": time.Now().UnixMilli(),
	})
}
