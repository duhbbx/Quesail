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

const preferencesSettingKey = "platform_preferences"

// PlatformPreferences mirrors Quesail Desktop ApplicationSettings for centralized governance.
type PlatformPreferences struct {
	General          GeneralPreferences          `json:"general"`
	Editor           EditorPreferences           `json:"editor"`
	QueryResult      QueryResultPreferences      `json:"queryResult"`
	Formatting       FormattingPreferences       `json:"formatting"`
	ObjectNavigation ObjectNavigationPreferences `json:"objectNavigation"`
	QuerySafety      QuerySafetyPreferences      `json:"querySafety"`
	Optimizer        OptimizerPreferences        `json:"optimizer"`
	SSH              SSHPreferences              `json:"ssh"`
}

type GeneralPreferences struct {
	ThemeMode                    string `json:"themeMode"`
	UILanguage                   string `json:"uiLanguage"`
	RestoreWorkspace             bool   `json:"restoreWorkspace"`
	ProdDefaultReadOnly          bool   `json:"prodDefaultReadOnly"`
	PiiMaskingEnabled            bool   `json:"piiMaskingEnabled"`
	RecordQueryHistory           bool   `json:"recordQueryHistory"`
	QueryHistoryRetentionDays    int    `json:"queryHistoryRetentionDays"`
	DisplayTimezone              string `json:"displayTimezone"`
	ConfirmCloseUnsavedQueryTab  bool   `json:"confirmCloseUnsavedQueryTab"`
	ProminentConnectionColorBanner bool `json:"prominentConnectionColorBanner"`
}

type EditorPreferences struct {
	EditorFontFamily           string `json:"editorFontFamily"`
	EditorFontSize             int    `json:"editorFontSize"`
	EditorIndentWidth          int    `json:"editorIndentWidth"`
	EditorWordWrap             bool   `json:"editorWordWrap"`
	ShowIndentGuides           bool   `json:"showIndentGuides"`
	EditorCompletion           bool   `json:"editorCompletion"`
	AutoTriggerAutocomplete    bool   `json:"autoTriggerAutocomplete"`
	CompletionAcceptOnEnter    bool   `json:"completionAcceptOnEnter"`
	CompletionMinPrefix        int    `json:"completionMinPrefix"`
	CompletionTriggerDelayMs   int    `json:"completionTriggerDelayMs"`
	UppercaseKeywordsOnSpace   bool   `json:"uppercaseKeywordsOnSpace"`
	CompletionQualifyWithAlias bool   `json:"completionQualifyWithAlias"`
	FormatSqlOnSave            bool   `json:"formatSqlOnSave"`
	HoverDdlPreview            bool   `json:"hoverDdlPreview"`
	SqlLineCommentInsertSpace  bool   `json:"sqlLineCommentInsertSpace"`
}

type QueryResultPreferences struct {
	QueryRowLimit           int    `json:"queryRowLimit"`
	DefaultTablePageSize    int    `json:"defaultTablePageSize"`
	QuerySplitLayout        string `json:"querySplitLayout"`
	MultiResultLayout       string `json:"multiResultLayout"`
	PrettyPrintJsonByDefault bool  `json:"prettyPrintJsonByDefault"`
	ShowGridColumnComments  bool   `json:"showGridColumnComments"`
	ShowColumnTypeInGridHeader bool `json:"showColumnTypeInGridHeader"`
	ShowResultRowNumbers    bool   `json:"showResultRowNumbers"`
	DefaultCopyFormat       string `json:"defaultCopyFormat"`
	DisplayBinaryAsHex      bool   `json:"displayBinaryAsHex"`
	DamengVarcharUnit       string `json:"damengVarcharUnit"`
	UseMonospaceGridFont    bool   `json:"useMonospaceGridFont"`
	CompactDataGridHeader   bool   `json:"compactDataGridHeader"`
	LastExportFormat        string `json:"lastExportFormat"`
}

type FormattingPreferences struct {
	Preset                    string `json:"preset"`
	KeywordCase               string `json:"keywordCase"`
	IndentWidth               int    `json:"indentWidth"`
	UseTabs                   bool   `json:"useTabs"`
	CommaStyle                string `json:"commaStyle"`
	BlankLinesBetweenStatements int  `json:"blankLinesBetweenStatements"`
}

type ObjectNavigationPreferences struct {
	AutoMetadata            bool   `json:"autoMetadata"`
	ShowSystemObjects       bool   `json:"showSystemObjects"`
	ShowColumns             bool   `json:"showColumns"`
	ShowCounts              bool   `json:"showCounts"`
	PrefetchCounts          bool   `json:"prefetchCounts"`
	ShowComments            bool   `json:"showComments"`
	ShowTableRowCounts      bool   `json:"showTableRowCounts"`
	SortObjectsAlphabetically bool `json:"sortObjectsAlphabetically"`
	SortCaseInsensitive     bool   `json:"sortCaseInsensitive"`
	AutoRefreshOnExpand     bool   `json:"autoRefreshOnExpand"`
	CatalogObjectLimit      int    `json:"catalogObjectLimit"`
	HiddenTablePrefixes     string `json:"hiddenTablePrefixes"`
	NavigatorRowHeightPx    int    `json:"navigatorRowHeightPx"`
	NavigatorFontSizePt     int    `json:"navigatorFontSizePt"`
}

type QuerySafetyPreferences struct {
	PromptOnProductionDml      bool   `json:"promptOnProductionDml"`
	DdlGuard                   string `json:"ddlGuard"`
	RequireWhereOnUpdateDelete bool   `json:"requireWhereOnUpdateDelete"`
	MaxDirectAffectRows        int    `json:"maxDirectAffectRows"`
	QueryStatementLimit        int    `json:"queryStatementLimit"`
	SqlFileStatementLimit      int    `json:"sqlFileStatementLimit"`
	DisableResultDataExport    bool   `json:"disableResultDataExport"`
}

type OptimizerPreferences struct {
	AssumedRows    int  `json:"assumedRows"`
	MemoryMiB      int  `json:"memoryMiB"`
	TimeMs         int  `json:"timeMs"`
	FilterPushdown bool `json:"filterPushdown"`
	JoinCommute    bool `json:"joinCommute"`
	JoinAssociate  bool `json:"joinAssociate"`
	Hep            bool `json:"hep"`
}

type SSHPreferences struct {
	CursorStyle            string `json:"cursorStyle"`
	CursorBlink            bool   `json:"cursorBlink"`
	KeepaliveIntervalSec   int    `json:"keepaliveIntervalSec"`
	ConnectTimeoutSec      int    `json:"connectTimeoutSec"`
	DefaultHighlightPreset string `json:"defaultHighlightPreset"`
}

func defaultPlatformPreferences() PlatformPreferences {
	return PlatformPreferences{
		General: GeneralPreferences{
			ThemeMode:                      "light",
			UILanguage:                     "zh_CN",
			RestoreWorkspace:               true,
			ProdDefaultReadOnly:            true,
			PiiMaskingEnabled:              true,
			RecordQueryHistory:             true,
			QueryHistoryRetentionDays:      90,
			DisplayTimezone:                "System",
			ConfirmCloseUnsavedQueryTab:    true,
			ProminentConnectionColorBanner: true,
		},
		Editor: EditorPreferences{
			EditorFontFamily:           "",
			EditorFontSize:             13,
			EditorIndentWidth:          2,
			EditorWordWrap:             false,
			ShowIndentGuides:           true,
			EditorCompletion:           true,
			AutoTriggerAutocomplete:    true,
			CompletionAcceptOnEnter:    true,
			CompletionMinPrefix:        1,
			CompletionTriggerDelayMs:   150,
			UppercaseKeywordsOnSpace:   false,
			CompletionQualifyWithAlias: false,
			FormatSqlOnSave:            false,
			HoverDdlPreview:            true,
			SqlLineCommentInsertSpace:  true,
		},
		QueryResult: QueryResultPreferences{
			QueryRowLimit:              1000,
			DefaultTablePageSize:       100,
			QuerySplitLayout:           "vertical",
			MultiResultLayout:          "tabs",
			PrettyPrintJsonByDefault:   true,
			ShowGridColumnComments:     true,
			ShowColumnTypeInGridHeader: false,
			ShowResultRowNumbers:       true,
			DefaultCopyFormat:          "tsv",
			DisplayBinaryAsHex:         false,
			DamengVarcharUnit:          "auto",
			UseMonospaceGridFont:       false,
			CompactDataGridHeader:      false,
			LastExportFormat:           "csv",
		},
		Formatting: FormattingPreferences{
			Preset:                      "Readable",
			KeywordCase:                 "Upper",
			IndentWidth:                 2,
			UseTabs:                     false,
			CommaStyle:                  "Trailing",
			BlankLinesBetweenStatements: 1,
		},
		ObjectNavigation: ObjectNavigationPreferences{
			AutoMetadata:              true,
			ShowSystemObjects:         true,
			ShowColumns:               true,
			ShowCounts:                true,
			PrefetchCounts:            true,
			ShowComments:              false,
			ShowTableRowCounts:        false,
			SortObjectsAlphabetically: true,
			SortCaseInsensitive:       true,
			AutoRefreshOnExpand:       false,
			CatalogObjectLimit:        1000,
			HiddenTablePrefixes:       "",
			NavigatorRowHeightPx:      24,
			NavigatorFontSizePt:       13,
		},
		QuerySafety: QuerySafetyPreferences{
			PromptOnProductionDml:      true,
			DdlGuard:                   "confirm",
			RequireWhereOnUpdateDelete: true,
			MaxDirectAffectRows:        500,
			QueryStatementLimit:        20,
			SqlFileStatementLimit:      2000,
			DisableResultDataExport:    false,
		},
		Optimizer: OptimizerPreferences{
			AssumedRows:    10000,
			MemoryMiB:      64,
			TimeMs:         2000,
			FilterPushdown: true,
			JoinCommute:    true,
			JoinAssociate:  true,
			Hep:            true,
		},
		SSH: SSHPreferences{
			CursorStyle:            "block",
			CursorBlink:            true,
			KeepaliveIntervalSec:   30,
			ConnectTimeoutSec:      10,
			DefaultHighlightPreset: "ops",
		},
	}
}

func clampIntRange(val, minVal, maxVal, fallback int) int {
	if val == 0 {
		return fallback
	}
	if val < minVal {
		return minVal
	}
	if val > maxVal {
		return maxVal
	}
	return val
}

func containsForbiddenSecretKeys(v any) (string, bool) {
	forbidden := map[string]bool{
		"password":      true,
		"passwd":        true,
		"secret":        true,
		"secretblob":    true,
		"token":         true,
		"accesstoken":   true,
		"refreshtoken":  true,
		"apikey":        true,
		"api_key":       true,
		"privatekey":    true,
		"private_key":   true,
		"passphrase":    true,
	}
	switch node := v.(type) {
	case map[string]any:
		for k, sub := range node {
			lk := strings.ToLower(strings.TrimSpace(k))
			if forbidden[lk] {
				return k, true
			}
			if bad, found := containsForbiddenSecretKeys(sub); found {
				return bad, true
			}
		}
	case []any:
		for _, item := range node {
			if bad, found := containsForbiddenSecretKeys(item); found {
				return bad, true
			}
		}
	}
	return "", false
}

func sanitizePlatformPreferences(p *PlatformPreferences) {
	defs := defaultPlatformPreferences()

	switch p.General.ThemeMode {
	case "light", "dark", "light-yellow", "light-green":
	default:
		p.General.ThemeMode = defs.General.ThemeMode
	}
	switch p.General.UILanguage {
	case "zh_CN", "zh_TW", "en_US", "fr_FR", "de_DE", "ja_JP", "ko_KR", "es_ES":
	default:
		p.General.UILanguage = defs.General.UILanguage
	}
	p.General.QueryHistoryRetentionDays = clampIntRange(p.General.QueryHistoryRetentionDays, 1, 3650, defs.General.QueryHistoryRetentionDays)
	if strings.TrimSpace(p.General.DisplayTimezone) == "" {
		p.General.DisplayTimezone = defs.General.DisplayTimezone
	}

	p.Editor.EditorFontSize = clampIntRange(p.Editor.EditorFontSize, 10, 28, defs.Editor.EditorFontSize)
	p.Editor.EditorIndentWidth = clampIntRange(p.Editor.EditorIndentWidth, 1, 8, defs.Editor.EditorIndentWidth)
	p.Editor.CompletionMinPrefix = clampIntRange(p.Editor.CompletionMinPrefix, 1, 6, defs.Editor.CompletionMinPrefix)
	p.Editor.CompletionTriggerDelayMs = clampIntRange(p.Editor.CompletionTriggerDelayMs, 0, 2000, defs.Editor.CompletionTriggerDelayMs)

	p.QueryResult.QueryRowLimit = clampIntRange(p.QueryResult.QueryRowLimit, 10, 5000, defs.QueryResult.QueryRowLimit)
	p.QueryResult.DefaultTablePageSize = clampIntRange(p.QueryResult.DefaultTablePageSize, 10, 1000, defs.QueryResult.DefaultTablePageSize)
	if p.QueryResult.QuerySplitLayout != "horizontal" && p.QueryResult.QuerySplitLayout != "vertical" {
		p.QueryResult.QuerySplitLayout = defs.QueryResult.QuerySplitLayout
	}
	if p.QueryResult.MultiResultLayout != "tabs" && p.QueryResult.MultiResultLayout != "stacked" {
		p.QueryResult.MultiResultLayout = defs.QueryResult.MultiResultLayout
	}
	if p.QueryResult.DefaultCopyFormat != "csv" && p.QueryResult.DefaultCopyFormat != "tsv" && p.QueryResult.DefaultCopyFormat != "json" {
		p.QueryResult.DefaultCopyFormat = defs.QueryResult.DefaultCopyFormat
	}
	if p.QueryResult.DamengVarcharUnit != "auto" && p.QueryResult.DamengVarcharUnit != "CHAR" && p.QueryResult.DamengVarcharUnit != "BYTE" {
		p.QueryResult.DamengVarcharUnit = defs.QueryResult.DamengVarcharUnit
	}
	if p.QueryResult.LastExportFormat != "csv" && p.QueryResult.LastExportFormat != "json" && p.QueryResult.LastExportFormat != "sql_insert" && p.QueryResult.LastExportFormat != "markdown" {
		p.QueryResult.LastExportFormat = defs.QueryResult.LastExportFormat
	}

	if p.Formatting.Preset != "Readable" && p.Formatting.Preset != "Compact" && p.Formatting.Preset != "Expanded" {
		p.Formatting.Preset = defs.Formatting.Preset
	}
	if p.Formatting.KeywordCase != "Upper" && p.Formatting.KeywordCase != "Lower" && p.Formatting.KeywordCase != "Preserve" {
		p.Formatting.KeywordCase = defs.Formatting.KeywordCase
	}
	p.Formatting.IndentWidth = clampIntRange(p.Formatting.IndentWidth, 1, 8, defs.Formatting.IndentWidth)
	if p.Formatting.CommaStyle != "Trailing" && p.Formatting.CommaStyle != "Leading" {
		p.Formatting.CommaStyle = defs.Formatting.CommaStyle
	}
	if p.Formatting.BlankLinesBetweenStatements < 0 {
		p.Formatting.BlankLinesBetweenStatements = 0
	} else if p.Formatting.BlankLinesBetweenStatements > 4 {
		p.Formatting.BlankLinesBetweenStatements = 4
	}

	p.ObjectNavigation.CatalogObjectLimit = clampIntRange(p.ObjectNavigation.CatalogObjectLimit, 50, 20000, defs.ObjectNavigation.CatalogObjectLimit)
	p.ObjectNavigation.NavigatorRowHeightPx = clampIntRange(p.ObjectNavigation.NavigatorRowHeightPx, 18, 40, defs.ObjectNavigation.NavigatorRowHeightPx)
	p.ObjectNavigation.NavigatorFontSizePt = clampIntRange(p.ObjectNavigation.NavigatorFontSizePt, 10, 20, defs.ObjectNavigation.NavigatorFontSizePt)

	if p.QuerySafety.DdlGuard != "allow" && p.QuerySafety.DdlGuard != "confirm" && p.QuerySafety.DdlGuard != "block" {
		p.QuerySafety.DdlGuard = defs.QuerySafety.DdlGuard
	}
	p.QuerySafety.MaxDirectAffectRows = clampIntRange(p.QuerySafety.MaxDirectAffectRows, 1, 100000, defs.QuerySafety.MaxDirectAffectRows)
	p.QuerySafety.QueryStatementLimit = clampIntRange(p.QuerySafety.QueryStatementLimit, 1, 500, defs.QuerySafety.QueryStatementLimit)
	p.QuerySafety.SqlFileStatementLimit = clampIntRange(p.QuerySafety.SqlFileStatementLimit, 10, 20000, defs.QuerySafety.SqlFileStatementLimit)

	p.Optimizer.AssumedRows = clampIntRange(p.Optimizer.AssumedRows, 100, 100000000, defs.Optimizer.AssumedRows)
	p.Optimizer.MemoryMiB = clampIntRange(p.Optimizer.MemoryMiB, 8, 8192, defs.Optimizer.MemoryMiB)
	p.Optimizer.TimeMs = clampIntRange(p.Optimizer.TimeMs, 50, 60000, defs.Optimizer.TimeMs)

	if p.SSH.CursorStyle != "remote" && p.SSH.CursorStyle != "block" && p.SSH.CursorStyle != "bar" && p.SSH.CursorStyle != "underline" {
		p.SSH.CursorStyle = defs.SSH.CursorStyle
	}
	p.SSH.KeepaliveIntervalSec = clampIntRange(p.SSH.KeepaliveIntervalSec, 5, 600, defs.SSH.KeepaliveIntervalSec)
	p.SSH.ConnectTimeoutSec = clampIntRange(p.SSH.ConnectTimeoutSec, 2, 120, defs.SSH.ConnectTimeoutSec)
	if strings.TrimSpace(p.SSH.DefaultHighlightPreset) == "" {
		p.SSH.DefaultHighlightPreset = defs.SSH.DefaultHighlightPreset
	}
}

func validateAndSanitizePreferences(raw []byte) (PlatformPreferences, error) {
	var probe any
	if err := json.Unmarshal(raw, &probe); err != nil {
		return PlatformPreferences{}, fmt.Errorf("首选项配置必须是合法 JSON 对象: %w", err)
	}
	if _, ok := probe.(map[string]any); !ok {
		return PlatformPreferences{}, errors.New("首选项配置必须是 JSON 对象")
	}
	if badKey, found := containsForbiddenSecretKeys(probe); found {
		return PlatformPreferences{}, fmt.Errorf("首选项配置禁止包含凭据或敏感字段 (%s)", badKey)
	}

	prefs := defaultPlatformPreferences()
	if err := json.Unmarshal(raw, &prefs); err != nil {
		return PlatformPreferences{}, fmt.Errorf("解析首选项配置失败: %w", err)
	}
	sanitizePlatformPreferences(&prefs)
	return prefs, nil
}

func (s *Server) loadPlatformPreferences(ctx context.Context) PlatformPreferences {
	prefs := defaultPlatformPreferences()
	if s.store == nil {
		return prefs
	}
	raw, err := s.store.GetSetting(ctx, preferencesSettingKey)
	if err != nil || strings.TrimSpace(raw) == "" {
		return prefs
	}
	_ = json.Unmarshal([]byte(raw), &prefs)
	sanitizePlatformPreferences(&prefs)
	return prefs
}

func (s *Server) handleGetPreferences(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	prefs := s.loadPlatformPreferences(r.Context())
	canEdit := p != nil && (p.IsSuperAdmin || p.HasCapability("settings:manage"))
	writeJSON(w, http.StatusOK, map[string]any{
		"preferences": prefs,
		"canEdit":     canEdit,
		"updatedMs":   time.Now().UnixMilli(),
	})
}

func (s *Server) handleSavePreferences(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	raw, err := io.ReadAll(io.LimitReader(r.Body, 512*1024))
	if err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	// Accept either { preferences: {...} } wrapper or direct PlatformPreferences JSON.
	var wrapper struct {
		Preferences json.RawMessage `json:"preferences"`
	}
	payloadBytes := raw
	if err := json.Unmarshal(raw, &wrapper); err == nil && len(wrapper.Preferences) > 0 {
		payloadBytes = wrapper.Preferences
	}
	prefs, err := validateAndSanitizePreferences(payloadBytes)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_preferences", err.Error())
		return
	}
	encoded, err := json.Marshal(prefs)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "encode_failed", err.Error())
		return
	}
	if err := s.store.SetSetting(r.Context(), preferencesSettingKey, string(encoded)); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	if s.audit != nil && p != nil {
		_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "settings", "update_preferences", "low", clientIP(r), nil)
	}
	if s.events != nil {
		s.events.Broadcast("preferences.updated", map[string]any{"preferences": prefs})
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"preferences": prefs,
		"canEdit":     true,
		"updatedMs":   time.Now().UnixMilli(),
	})
}

func (s *Server) handleResetPreferences(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	prefs := defaultPlatformPreferences()
	encoded, err := json.Marshal(prefs)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "encode_failed", err.Error())
		return
	}
	if err := s.store.SetSetting(r.Context(), preferencesSettingKey, string(encoded)); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	if s.audit != nil && p != nil {
		_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "settings", "reset_preferences", "low", clientIP(r), nil)
	}
	if s.events != nil {
		s.events.Broadcast("preferences.updated", map[string]any{"preferences": prefs})
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"preferences": prefs,
		"canEdit":     true,
		"updatedMs":   time.Now().UnixMilli(),
	})
}
