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

// UserGeneralOverrides stores personal general preferences (excluding platform security guardrails).
type UserGeneralOverrides struct {
	ThemeMode                      *string `json:"themeMode,omitempty"`
	UILanguage                     *string `json:"uiLanguage,omitempty"`
	RestoreWorkspace               *bool   `json:"restoreWorkspace,omitempty"`
	DisplayTimezone                *string `json:"displayTimezone,omitempty"`
	ConfirmCloseUnsavedQueryTab    *bool   `json:"confirmCloseUnsavedQueryTab,omitempty"`
	ProminentConnectionColorBanner *bool   `json:"prominentConnectionColorBanner,omitempty"`
}

// UserEditorOverrides stores per-user SQL editor overrides on top of platform defaults.
type UserEditorOverrides struct {
	EditorFontFamily           *string `json:"editorFontFamily,omitempty"`
	EditorFontSize             *int    `json:"editorFontSize,omitempty"`
	EditorIndentWidth          *int    `json:"editorIndentWidth,omitempty"`
	EditorWordWrap             *bool   `json:"editorWordWrap,omitempty"`
	ShowIndentGuides           *bool   `json:"showIndentGuides,omitempty"`
	EditorCompletion           *bool   `json:"editorCompletion,omitempty"`
	AutoTriggerAutocomplete    *bool   `json:"autoTriggerAutocomplete,omitempty"`
	CompletionAcceptOnEnter    *bool   `json:"completionAcceptOnEnter,omitempty"`
	CompletionMinPrefix        *int    `json:"completionMinPrefix,omitempty"`
	CompletionTriggerDelayMs   *int    `json:"completionTriggerDelayMs,omitempty"`
	UppercaseKeywordsOnSpace   *bool   `json:"uppercaseKeywordsOnSpace,omitempty"`
	CompletionQualifyWithAlias *bool   `json:"completionQualifyWithAlias,omitempty"`
	FormatSqlOnSave            *bool   `json:"formatSqlOnSave,omitempty"`
	HoverDdlPreview            *bool   `json:"hoverDdlPreview,omitempty"`
	SqlLineCommentInsertSpace  *bool   `json:"sqlLineCommentInsertSpace,omitempty"`
}

// UserObjectNavigationOverrides stores per-user overrides on top of platform object-navigation preferences.
type UserObjectNavigationOverrides struct {
	AutoMetadata              *bool   `json:"autoMetadata,omitempty"`
	ShowCounts                *bool   `json:"showCounts,omitempty"`
	PrefetchCounts            *bool   `json:"prefetchCounts,omitempty"`
	ShowTableRowCounts        *bool   `json:"showTableRowCounts,omitempty"`
	ShowComments              *bool   `json:"showComments,omitempty"`
	ShowColumns               *bool   `json:"showColumns,omitempty"`
	ShowSystemObjects         *bool   `json:"showSystemObjects,omitempty"`
	SortObjectsAlphabetically *bool   `json:"sortObjectsAlphabetically,omitempty"`
	SortCaseInsensitive       *bool   `json:"sortCaseInsensitive,omitempty"`
	AutoRefreshOnExpand       *bool   `json:"autoRefreshOnExpand,omitempty"`
	CatalogObjectLimit        *int    `json:"catalogObjectLimit,omitempty"`
	HiddenTablePrefixes       *string `json:"hiddenTablePrefixes,omitempty"`
	NavigatorRowHeightPx      *int    `json:"navigatorRowHeightPx,omitempty"`
	NavigatorFontSizePt       *int    `json:"navigatorFontSizePt,omitempty"`
}

// UserQueryResultOverrides stores per-user overrides on top of platform query/grid display preferences.
type UserQueryResultOverrides struct {
	QueryRowLimit              *int    `json:"queryRowLimit,omitempty"`
	DefaultTablePageSize       *int    `json:"defaultTablePageSize,omitempty"`
	QuerySplitLayout           *string `json:"querySplitLayout,omitempty"`
	MultiResultLayout          *string `json:"multiResultLayout,omitempty"`
	PrettyPrintJsonByDefault   *bool   `json:"prettyPrintJsonByDefault,omitempty"`
	ShowGridColumnComments     *bool   `json:"showGridColumnComments,omitempty"`
	ShowColumnTypeInGridHeader *bool   `json:"showColumnTypeInGridHeader,omitempty"`
	ShowResultRowNumbers       *bool   `json:"showResultRowNumbers,omitempty"`
	DefaultCopyFormat          *string `json:"defaultCopyFormat,omitempty"`
	DisplayBinaryAsHex         *bool   `json:"displayBinaryAsHex,omitempty"`
	DamengVarcharUnit          *string `json:"damengVarcharUnit,omitempty"`
	UseMonospaceGridFont       *bool   `json:"useMonospaceGridFont,omitempty"`
	CompactDataGridHeader      *bool   `json:"compactDataGridHeader,omitempty"`
	LastExportFormat           *string `json:"lastExportFormat,omitempty"`
}

// UserFormattingOverrides stores per-user SQL formatter overrides on top of platform defaults.
type UserFormattingOverrides struct {
	Preset                      *string `json:"preset,omitempty"`
	KeywordCase                 *string `json:"keywordCase,omitempty"`
	IndentWidth                 *int    `json:"indentWidth,omitempty"`
	UseTabs                     *bool   `json:"useTabs,omitempty"`
	CommaStyle                  *string `json:"commaStyle,omitempty"`
	BlankLinesBetweenStatements *int    `json:"blankLinesBetweenStatements,omitempty"`
}

// UserOptimizerOverrides stores per-user optimizer/EXPLAIN preferences on top of platform defaults.
type UserOptimizerOverrides struct {
	AssumedRows    *int  `json:"assumedRows,omitempty"`
	MemoryMiB      *int  `json:"memoryMiB,omitempty"`
	TimeMs         *int  `json:"timeMs,omitempty"`
	FilterPushdown *bool `json:"filterPushdown,omitempty"`
	JoinCommute    *bool `json:"joinCommute,omitempty"`
	JoinAssociate  *bool `json:"joinAssociate,omitempty"`
	Hep            *bool `json:"hep,omitempty"`
}

// UserSSHOverrides stores per-user SSH terminal overrides on top of platform defaults.
type UserSSHOverrides struct {
	CursorStyle            *string `json:"cursorStyle,omitempty"`
	CursorBlink            *bool   `json:"cursorBlink,omitempty"`
	KeepaliveIntervalSec   *int    `json:"keepaliveIntervalSec,omitempty"`
	ConnectTimeoutSec      *int    `json:"connectTimeoutSec,omitempty"`
	DefaultHighlightPreset *string `json:"defaultHighlightPreset,omitempty"`
}

// UserWorkbenchPreferences stores per-user workbench overrides isolated by user ID.
// Platform governance fields (prodDefaultReadOnly, piiMaskingEnabled, recordQueryHistory, querySafety) stay admin-only.
type UserWorkbenchPreferences struct {
	General          *UserGeneralOverrides          `json:"general,omitempty"`
	Editor           *UserEditorOverrides           `json:"editor,omitempty"`
	QueryResult      *UserQueryResultOverrides      `json:"queryResult,omitempty"`
	Formatting       *UserFormattingOverrides       `json:"formatting,omitempty"`
	ObjectNavigation *UserObjectNavigationOverrides `json:"objectNavigation,omitempty"`
	Optimizer        *UserOptimizerOverrides        `json:"optimizer,omitempty"`
	SSH              *UserSSHOverrides              `json:"ssh,omitempty"`
}

func userPreferencesKey(userID string) string {
	return "user_prefs:" + userID
}

func clampIntPtr(v *int, minVal, maxVal int) {
	if v == nil {
		return
	}
	if *v < minVal {
		*v = minVal
	} else if *v > maxVal {
		*v = maxVal
	}
}

func validateEnumPtr(v **string, allowed ...string) {
	if v == nil || *v == nil {
		return
	}
	val := **v
	for _, opt := range allowed {
		if val == opt {
			return
		}
	}
	*v = nil
}

func sanitizeUserWorkbenchPreferences(in *UserWorkbenchPreferences) {
	if in == nil {
		return
	}
	if g := in.General; g != nil {
		validateEnumPtr(&g.ThemeMode, "light", "dark", "light-yellow", "light-green")
		validateEnumPtr(&g.UILanguage, "zh_CN", "zh_TW", "en_US", "fr_FR", "de_DE", "ja_JP", "ko_KR", "es_ES")
		if g.DisplayTimezone != nil {
			trimmed := truncateRunes(strings.TrimSpace(*g.DisplayTimezone), 64)
			if trimmed == "" {
				g.DisplayTimezone = nil
			} else {
				g.DisplayTimezone = &trimmed
			}
		}
		if g.ThemeMode == nil && g.UILanguage == nil && g.RestoreWorkspace == nil &&
			g.DisplayTimezone == nil && g.ConfirmCloseUnsavedQueryTab == nil &&
			g.ProminentConnectionColorBanner == nil {
			in.General = nil
		}
	}
	if ed := in.Editor; ed != nil {
		if ed.EditorFontFamily != nil {
			trimmed := truncateRunes(strings.TrimSpace(*ed.EditorFontFamily), 128)
			ed.EditorFontFamily = &trimmed
		}
		clampIntPtr(ed.EditorFontSize, 10, 28)
		clampIntPtr(ed.EditorIndentWidth, 1, 8)
		clampIntPtr(ed.CompletionMinPrefix, 1, 6)
		clampIntPtr(ed.CompletionTriggerDelayMs, 0, 2000)
		if ed.EditorFontFamily == nil && ed.EditorFontSize == nil && ed.EditorIndentWidth == nil &&
			ed.EditorWordWrap == nil && ed.ShowIndentGuides == nil && ed.EditorCompletion == nil &&
			ed.AutoTriggerAutocomplete == nil && ed.CompletionAcceptOnEnter == nil &&
			ed.CompletionMinPrefix == nil && ed.CompletionTriggerDelayMs == nil &&
			ed.UppercaseKeywordsOnSpace == nil && ed.CompletionQualifyWithAlias == nil &&
			ed.FormatSqlOnSave == nil && ed.HoverDdlPreview == nil && ed.SqlLineCommentInsertSpace == nil {
			in.Editor = nil
		}
	}
	if qr := in.QueryResult; qr != nil {
		clampIntPtr(qr.QueryRowLimit, 10, 5000)
		clampIntPtr(qr.DefaultTablePageSize, 10, 1000)
		validateEnumPtr(&qr.QuerySplitLayout, "horizontal", "vertical")
		validateEnumPtr(&qr.MultiResultLayout, "tabs", "stacked")
		validateEnumPtr(&qr.DefaultCopyFormat, "csv", "tsv", "json")
		validateEnumPtr(&qr.DamengVarcharUnit, "auto", "CHAR", "BYTE")
		validateEnumPtr(&qr.LastExportFormat, "csv", "json", "sql_insert", "markdown")
		if qr.QueryRowLimit == nil && qr.DefaultTablePageSize == nil && qr.QuerySplitLayout == nil &&
			qr.MultiResultLayout == nil && qr.PrettyPrintJsonByDefault == nil &&
			qr.ShowGridColumnComments == nil && qr.ShowColumnTypeInGridHeader == nil &&
			qr.ShowResultRowNumbers == nil && qr.DefaultCopyFormat == nil &&
			qr.DisplayBinaryAsHex == nil && qr.DamengVarcharUnit == nil &&
			qr.UseMonospaceGridFont == nil && qr.CompactDataGridHeader == nil && qr.LastExportFormat == nil {
			in.QueryResult = nil
		}
	}
	if fm := in.Formatting; fm != nil {
		validateEnumPtr(&fm.Preset, "Readable", "Compact", "Expanded")
		validateEnumPtr(&fm.KeywordCase, "Upper", "Lower", "Preserve")
		clampIntPtr(fm.IndentWidth, 1, 8)
		validateEnumPtr(&fm.CommaStyle, "Trailing", "Leading")
		clampIntPtr(fm.BlankLinesBetweenStatements, 0, 4)
		if fm.Preset == nil && fm.KeywordCase == nil && fm.IndentWidth == nil &&
			fm.UseTabs == nil && fm.CommaStyle == nil && fm.BlankLinesBetweenStatements == nil {
			in.Formatting = nil
		}
	}
	if on := in.ObjectNavigation; on != nil {
		clampIntPtr(on.CatalogObjectLimit, 50, 20000)
		clampIntPtr(on.NavigatorRowHeightPx, 18, 40)
		clampIntPtr(on.NavigatorFontSizePt, 10, 20)
		if on.HiddenTablePrefixes != nil {
			trimmed := truncateRunes(strings.TrimSpace(*on.HiddenTablePrefixes), 512)
			on.HiddenTablePrefixes = &trimmed
		}
		if on.AutoMetadata == nil && on.ShowCounts == nil && on.PrefetchCounts == nil &&
			on.ShowTableRowCounts == nil && on.ShowComments == nil && on.ShowColumns == nil &&
			on.ShowSystemObjects == nil && on.SortObjectsAlphabetically == nil &&
			on.SortCaseInsensitive == nil && on.AutoRefreshOnExpand == nil &&
			on.CatalogObjectLimit == nil && on.HiddenTablePrefixes == nil &&
			on.NavigatorRowHeightPx == nil && on.NavigatorFontSizePt == nil {
			in.ObjectNavigation = nil
		}
	}
	if op := in.Optimizer; op != nil {
		clampIntPtr(op.AssumedRows, 100, 100000000)
		clampIntPtr(op.MemoryMiB, 8, 8192)
		clampIntPtr(op.TimeMs, 50, 60000)
		if op.AssumedRows == nil && op.MemoryMiB == nil && op.TimeMs == nil &&
			op.FilterPushdown == nil && op.JoinCommute == nil && op.JoinAssociate == nil && op.Hep == nil {
			in.Optimizer = nil
		}
	}
	if sh := in.SSH; sh != nil {
		validateEnumPtr(&sh.CursorStyle, "remote", "block", "bar", "underline")
		clampIntPtr(sh.KeepaliveIntervalSec, 5, 600)
		clampIntPtr(sh.ConnectTimeoutSec, 2, 120)
		if sh.DefaultHighlightPreset != nil {
			trimmed := truncateRunes(strings.TrimSpace(*sh.DefaultHighlightPreset), 32)
			if trimmed == "" {
				sh.DefaultHighlightPreset = nil
			} else {
				sh.DefaultHighlightPreset = &trimmed
			}
		}
		if sh.CursorStyle == nil && sh.CursorBlink == nil && sh.KeepaliveIntervalSec == nil &&
			sh.ConnectTimeoutSec == nil && sh.DefaultHighlightPreset == nil {
			in.SSH = nil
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
	raw, err := io.ReadAll(io.LimitReader(r.Body, 256*1024))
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
