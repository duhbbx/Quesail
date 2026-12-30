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
	"github.com/quesail/quesail/services/web-api/internal/sqllint"
)

const sqlPatternDSLSettingKey = "sql_pattern_dsl_v1"

// PatternDSLConfig stores team-wide Ast-Grep SQL Pattern DSL rules
// evaluated during change ticket pre-checks via libquesail_sql_c.
type PatternDSLConfig struct {
	DSLText      string `json:"dslText"`
	Enabled      bool   `json:"enabled"`
	BlockOnError bool   `json:"blockOnError"`
	UpdatedAt    string `json:"updatedAt,omitempty"`
	UpdatedBy    string `json:"updatedBy,omitempty"`
	CanEdit      bool   `json:"canEdit"`
}

var (
	patternDSLMu    sync.RWMutex
	patternDSLCache PatternDSLConfig
	patternDSLInit  bool
)

func (s *Server) loadPatternDSLConfig(ctx context.Context) PatternDSLConfig {
	patternDSLMu.RLock()
	if patternDSLInit && s.store == nil {
		cfg := patternDSLCache
		patternDSLMu.RUnlock()
		return cfg
	}
	patternDSLMu.RUnlock()

	if s.store != nil {
		raw, err := s.store.GetSetting(ctx, sqlPatternDSLSettingKey)
		if err == nil && strings.TrimSpace(raw) != "" {
			var cfg PatternDSLConfig
			if json.Unmarshal([]byte(raw), &cfg) == nil {
				return cfg
			}
		}
	}
	return PatternDSLConfig{}
}

func (s *Server) savePatternDSLConfig(ctx context.Context, cfg PatternDSLConfig) error {
	if s.store != nil {
		encoded, err := json.Marshal(cfg)
		if err != nil {
			return err
		}
		if err := s.store.SetSetting(ctx, sqlPatternDSLSettingKey, string(encoded)); err != nil {
			return err
		}
	}
	patternDSLMu.Lock()
	patternDSLCache = cfg
	patternDSLInit = true
	patternDSLMu.Unlock()
	return nil
}

func (s *Server) handleGetSQLPatternDSL(w http.ResponseWriter, r *http.Request) {
	cfg := s.loadPatternDSLConfig(r.Context())
	p, _ := rbac.FromContext(r.Context())
	cfg.CanEdit = p != nil && (p.IsSuperAdmin || p.HasCapability("policies:manage"))
	writeJSON(w, http.StatusOK, cfg)
}

func (s *Server) handleSaveSQLPatternDSL(w http.ResponseWriter, r *http.Request) {
	var body struct {
		DSLText      string `json:"dslText"`
		Enabled      bool   `json:"enabled"`
		BlockOnError bool   `json:"blockOnError"`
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
	cfg := PatternDSLConfig{
		DSLText:      body.DSLText,
		Enabled:      body.Enabled,
		BlockOnError: body.BlockOnError,
		UpdatedAt:    time.Now().UTC().Format(time.RFC3339),
		UpdatedBy:    updatedBy,
		CanEdit:      true,
	}
	if err := s.savePatternDSLConfig(r.Context(), cfg); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, cfg)
}

func (s *Server) handleTestSQLPatternDSL(w http.ResponseWriter, r *http.Request) {
	var body struct {
		Dialect string `json:"dialect"`
		SQL     string `json:"sql"`
		DSLText string `json:"dslText"`
	}
	if err := decodeJSON(r, &body); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	k := sqlkernel.Default()
	if !k.Available() {
		writeError(w, http.StatusServiceUnavailable, "sql_kernel_unavailable", sqlkernel.ErrUnavailable.Error())
		return
	}
	resp, err := k.DeepLint(sqlkernel.DeepLintRequest{
		Dialect:    firstString(body.Dialect, "postgresql"),
		SQL:        body.SQL,
		PatternDSL: body.DSLText,
	})
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, resp)
}

// evaluateV16PatternAndDeepLint runs v16 deep semantic lint + active team
// Pattern DSL rules during ticket submission and approval pre-checks.
func (s *Server) evaluateV16PatternAndDeepLint(ctx context.Context, sqlText, dialect, envTier string) []sqllint.Violation {
	k := sqlkernel.Default()
	if !k.Available() || strings.TrimSpace(sqlText) == "" {
		return nil
	}
	cfg := s.loadPatternDSLConfig(ctx)
	activeDSL := ""
	if cfg.Enabled && strings.TrimSpace(cfg.DSLText) != "" {
		activeDSL = cfg.DSLText
	}
	resp, err := k.DeepLint(sqlkernel.DeepLintRequest{
		Dialect:    firstString(dialect, "postgresql"),
		SQL:        sqlText,
		PatternDSL: activeDSL,
	})
	if err != nil || !resp.OK || len(resp.Diagnostics) == 0 {
		return nil
	}
	out := make([]sqllint.Violation, 0, len(resp.Diagnostics))
	for _, d := range resp.Diagnostics {
		sev := strings.ToLower(d.Severity)
		action := "warn"
		outSev := "warning"
		if sev == "error" {
			outSev = "error"
			if strings.EqualFold(envTier, "prod") || cfg.BlockOnError {
				action = "block"
			}
		}
		ruleID := d.RuleID
		if ruleID == "" {
			ruleID = "V16_DEEP_LINT"
		}
		line := d.Line
		if line <= 0 {
			line = 1
		}
		col := d.Column
		if col <= 0 {
			col = 1
		}
		out = append(out, sqllint.Violation{
			RuleID:    ruleID,
			RuleName:  ruleID,
			Action:    action,
			Severity:  outSev,
			Line:      line,
			Column:    col,
			EndLine:   maxInt(line, d.EndLine),
			EndColumn: maxInt(col+1, d.EndColumn),
			Message:   d.Message,
		})
	}
	return out
}
