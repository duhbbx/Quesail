package httpapi

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

// UserObjectNavigationOverrides stores per-user overrides on top of platform object-navigation preferences.
type UserObjectNavigationOverrides struct {
	ShowCounts                *bool   `json:"showCounts,omitempty"`
	PrefetchCounts            *bool   `json:"prefetchCounts,omitempty"`
	ShowTableRowCounts        *bool   `json:"showTableRowCounts,omitempty"`
	ShowComments              *bool   `json:"showComments,omitempty"`
	ShowColumns               *bool   `json:"showColumns,omitempty"`
	ShowSystemObjects         *bool   `json:"showSystemObjects,omitempty"`
	SortObjectsAlphabetically *bool   `json:"sortObjectsAlphabetically,omitempty"`
	SortCaseInsensitive       *bool   `json:"sortCaseInsensitive,omitempty"`
	AutoRefreshOnExpand       *bool   `json:"autoRefreshOnExpand,omitempty"`
	HiddenTablePrefixes       *string `json:"hiddenTablePrefixes,omitempty"`
}

// UserQueryResultOverrides stores per-user overrides on top of platform query/grid display preferences.
type UserQueryResultOverrides struct {
	ShowGridColumnComments     *bool `json:"showGridColumnComments,omitempty"`
	ShowColumnTypeInGridHeader *bool `json:"showColumnTypeInGridHeader,omitempty"`
}

// UserWorkbenchPreferences stores per-user workbench display overrides isolated by user ID.
type UserWorkbenchPreferences struct {
	ObjectNavigation *UserObjectNavigationOverrides `json:"objectNavigation,omitempty"`
	QueryResult      *UserQueryResultOverrides      `json:"queryResult,omitempty"`
}

func userPreferencesKey(userID string) string {
	return "user_prefs:" + userID
}

func sanitizeUserWorkbenchPreferences(in *UserWorkbenchPreferences) {
	if in == nil {
		return
	}
	if in.ObjectNavigation != nil {
		if in.ObjectNavigation.HiddenTablePrefixes != nil {
			trimmed := truncateRunes(strings.TrimSpace(*in.ObjectNavigation.HiddenTablePrefixes), 512)
			in.ObjectNavigation.HiddenTablePrefixes = &trimmed
		}
		on := in.ObjectNavigation
		if on.ShowCounts == nil &&
			on.PrefetchCounts == nil &&
			on.ShowTableRowCounts == nil &&
			on.ShowComments == nil &&
			on.ShowColumns == nil &&
			on.ShowSystemObjects == nil &&
			on.SortObjectsAlphabetically == nil &&
			on.SortCaseInsensitive == nil &&
			on.AutoRefreshOnExpand == nil &&
			on.HiddenTablePrefixes == nil {
			in.ObjectNavigation = nil
		}
	}
	if in.QueryResult != nil {
		qr := in.QueryResult
		if qr.ShowGridColumnComments == nil && qr.ShowColumnTypeInGridHeader == nil {
			in.QueryResult = nil
		}
	}
}

func parseUserWorkbenchPreferences(raw []byte) (UserWorkbenchPreferences, error) {
	var probe any
	if err := json.Unmarshal(raw, &probe); err != nil {
		return UserWorkbenchPreferences{}, fmt.Errorf("个人首选项必须是合法 JSON 对象: %w", err)
	}
	if _, ok := probe.(map[string]any); !ok {
		return UserWorkbenchPreferences{}, errors.New("个人首选项必须是 JSON 对象")
	}
	if badKey, found := containsForbiddenSecretKeys(probe); found {
		return UserWorkbenchPreferences{}, fmt.Errorf("个人首选项禁止包含凭据或敏感字段 (%s)", badKey)
	}
	var out UserWorkbenchPreferences
	if err := json.Unmarshal(raw, &out); err != nil {
		return UserWorkbenchPreferences{}, fmt.Errorf("解析个人首选项失败: %w", err)
	}
	sanitizeUserWorkbenchPreferences(&out)
	return out, nil
}

func (s *Server) loadUserWorkbenchPreferences(ctx context.Context, userID string) UserWorkbenchPreferences {
	var out UserWorkbenchPreferences
	if s.store == nil || strings.TrimSpace(userID) == "" {
		return out
	}
	raw, err := s.store.GetSetting(ctx, userPreferencesKey(userID))
	if err != nil || strings.TrimSpace(raw) == "" {
		return out
	}
	_ = json.Unmarshal([]byte(raw), &out)
	sanitizeUserWorkbenchPreferences(&out)
	return out
}

func (s *Server) handleGetMyPreferences(w http.ResponseWriter, r *http.Request) {
	p, ok := rbac.FromContext(r.Context())
	if !ok || p == nil {
		writeError(w, http.StatusUnauthorized, "unauthorized", "未登录或会话已失效")
		return
	}
	prefs := s.loadUserWorkbenchPreferences(r.Context(), p.User.ID)
	writeJSON(w, http.StatusOK, map[string]any{
		"preferences": prefs,
		"updatedMs":   time.Now().UnixMilli(),
	})
}

func (s *Server) handleSaveMyPreferences(w http.ResponseWriter, r *http.Request) {
	p, ok := rbac.FromContext(r.Context())
	if !ok || p == nil {
		writeError(w, http.StatusUnauthorized, "unauthorized", "未登录或会话已失效")
		return
	}
	raw, err := io.ReadAll(io.LimitReader(r.Body, 64*1024))
	if err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	var wrapper struct {
		Preferences json.RawMessage `json:"preferences"`
	}
	payloadBytes := raw
	if err := json.Unmarshal(raw, &wrapper); err == nil && len(wrapper.Preferences) > 0 {
		payloadBytes = wrapper.Preferences
	}
	prefs, err := parseUserWorkbenchPreferences(payloadBytes)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_user_preferences", err.Error())
		return
	}
	encoded, err := json.Marshal(prefs)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "encode_failed", err.Error())
		return
	}
	if err := s.store.SetSetting(r.Context(), userPreferencesKey(p.User.ID), string(encoded)); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"preferences": prefs,
		"updatedMs":   time.Now().UnixMilli(),
	})
}

func (s *Server) handleResetMyPreferences(w http.ResponseWriter, r *http.Request) {
	p, ok := rbac.FromContext(r.Context())
	if !ok || p == nil {
		writeError(w, http.StatusUnauthorized, "unauthorized", "未登录或会话已失效")
		return
	}
	prefs := UserWorkbenchPreferences{}
	encoded, err := json.Marshal(prefs)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "encode_failed", err.Error())
		return
	}
	if err := s.store.SetSetting(r.Context(), userPreferencesKey(p.User.ID), string(encoded)); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"preferences": prefs,
		"updatedMs":   time.Now().UnixMilli(),
	})
}
