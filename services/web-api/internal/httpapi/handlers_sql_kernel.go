package httpapi

import (
	"encoding/json"
	"net/http"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/sqllint"
	"github.com/quesail/quesail/services/web-api/internal/sqlkernel"
)

func (s *Server) handleSQLKernelStatus(w http.ResponseWriter, _ *http.Request) {
	k := sqlkernel.Default()
	writeJSON(w, http.StatusOK, map[string]any{
		"available":  k.Available(),
		"abiVersion": k.ABIVersion(),
		"libPath":    k.LibPath(),
	})
}

func (s *Server) handleSQLKernelParseCST(w http.ResponseWriter, r *http.Request) {
	var req sqlkernel.ParseCSTRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	k := sqlkernel.Default()
	if !k.Available() {
		writeError(w, http.StatusServiceUnavailable, "sql_kernel_unavailable", sqlkernel.ErrUnavailable.Error())
		return
	}
	resp, err := k.ParseCST(req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, resp)
}

func (s *Server) handleSQLKernelLint(w http.ResponseWriter, r *http.Request) {
	var body struct {
		sqlkernel.LintRequest
		EnvTier  string `json:"envTier,omitempty"`
		RulePack string `json:"rulePack,omitempty"`
	}
	if err := decodeJSON(r, &body); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	k := sqlkernel.Default()
	if k.Available() {
		if strings.TrimSpace(body.Dialect) == "" {
			body.Dialect = "postgresql"
		}
		rulePack := strings.TrimSpace(body.RulePack)
		if rulePack == "" && len(body.LintConfig) == 0 && strings.TrimSpace(body.LintConfigYAML) == "" && strings.TrimSpace(body.CustomRulesRaw) == "" && len(body.CustomRules) == 0 {
			rulePack = s.activeTeamRulePackContent(r.Context())
		}
		if rulePack == "" && strings.TrimSpace(body.LintConfigYAML) == "" && len(body.LintConfig) == 0 && len(body.CustomRules) == 0 {
			if pack := s.loadCustomLintPack(r.Context()); pack.Enabled && strings.TrimSpace(pack.YAMLText) != "" {
				body.LintConfigYAML = pack.YAMLText
			}
		}
		resp, err := k.LintWithRulePack(body.LintRequest, rulePack)
		if err != nil {
			writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
			return
		}
		writeJSON(w, http.StatusOK, map[string]any{
			"engine":       "quesail_sql_c",
			"ok":           resp.OK,
			"abiVersion":   resp.ABIVersion,
			"dialect":      resp.Dialect,
			"diagnostics":  resp.Diagnostics,
			"errorCount":   resp.ErrorCount,
			"warningCount": resp.WarningCount,
			"infoCount":    resp.InfoCount,
			"hintCount":    resp.HintCount,
			"blocked":      resp.Blocked,
			"error":        resp.Error,
		})
		return
	}
	// Graceful fallback to pure-Go sqllint when native kernel dylib is absent.
	rules := s.loadSQLLintRules(r.Context())
	violations := sqllint.Evaluate(body.SQL, firstString(body.EnvTier, "prod"), rules)
	diags := make([]sqlkernel.Diagnostic, 0, len(violations))
	errCount, warnCount := 0, 0
	for _, v := range violations {
		sev := strings.ToLower(string(v.Severity))
		if sev == "error" || sev == "block" {
			errCount++
			sev = "error"
		} else {
			warnCount++
			sev = "warning"
		}
		diags = append(diags, sqlkernel.Diagnostic{
			RuleID:    v.RuleID,
			Severity:  sev,
			Message:   v.RuleName + "：" + v.Message,
			Line:      v.Line,
			Column:    v.Column,
			EndLine:   v.EndLine,
			EndColumn: v.EndColumn,
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"engine":       "go_fallback",
		"ok":           true,
		"dialect":      firstString(body.Dialect, "postgresql"),
		"diagnostics":  diags,
		"errorCount":   errCount,
		"warningCount": warnCount,
		"infoCount":    0,
		"hintCount":    0,
		"blocked":      errCount > 0,
	})
}

func (s *Server) handleSQLKernelFormat(w http.ResponseWriter, r *http.Request) {
	var req sqlkernel.FormatRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	k := sqlkernel.Default()
	if !k.Available() {
		writeError(w, http.StatusServiceUnavailable, "sql_kernel_unavailable", sqlkernel.ErrUnavailable.Error())
		return
	}
	resp, err := k.Format(req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, resp)
}

func (s *Server) handleSQLKernelComplete(w http.ResponseWriter, r *http.Request) {
	var req sqlkernel.CompleteRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	k := sqlkernel.Default()
	if !k.Available() {
		writeError(w, http.StatusServiceUnavailable, "sql_kernel_unavailable", sqlkernel.ErrUnavailable.Error())
		return
	}
	resp, err := k.Complete(req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, resp)
}

func (s *Server) handleSQLKernelConvert(w http.ResponseWriter, r *http.Request) {
	var req sqlkernel.ConvertRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	k := sqlkernel.Default()
	if !k.Available() {
		writeError(w, http.StatusServiceUnavailable, "sql_kernel_unavailable", sqlkernel.ErrUnavailable.Error())
		return
	}
	resp, err := k.ConvertWithFidelity(req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, resp)
}

func (s *Server) handleSQLKernelOptimize(w http.ResponseWriter, r *http.Request) {
	var req sqlkernel.OptimizeRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	k := sqlkernel.Default()
	if !k.Available() {
		writeError(w, http.StatusServiceUnavailable, "sql_kernel_unavailable", sqlkernel.ErrUnavailable.Error())
		return
	}
	resp, err := k.Optimize(req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, resp)
}

func (s *Server) handleSQLKernelExplainFeedback(w http.ResponseWriter, r *http.Request) {
	var req sqlkernel.ExplainFeedbackRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	k := sqlkernel.Default()
	if !k.Available() {
		writeError(w, http.StatusServiceUnavailable, "sql_kernel_unavailable", sqlkernel.ErrUnavailable.Error())
		return
	}
	resp, err := k.ExplainFeedback(req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, resp)
}

var _ = json.RawMessage{}
