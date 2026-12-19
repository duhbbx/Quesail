package httpapi

import (
	"context"
	"encoding/json"
	"net/http"
	"strings"
	"sync"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/sqlkernel"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

const sqlLintRulePacksSettingKey = "sql_lint_rule_packs_v1"

// TeamRulePack stores a shared JSON or YAML custom lint rule pack.
type TeamRulePack struct {
	ID        string `json:"id"`
	Name      string `json:"name"`
	Format    string `json:"format"` // json | yaml
	Content   string `json:"content"`
	Enabled   bool   `json:"enabled"`
	UpdatedAt string `json:"updatedAt,omitempty"`
	UpdatedBy string `json:"updatedBy,omitempty"`
}

var (
	rulePackMemMu    sync.RWMutex
	rulePackMemCache []TeamRulePack
	rulePackMemInit  bool
)

func (s *Server) loadTeamRulePacks(ctx context.Context) []TeamRulePack {
	rulePackMemMu.RLock()
	if rulePackMemInit && s.store == nil {
		out := make([]TeamRulePack, len(rulePackMemCache))
		copy(out, rulePackMemCache)
		rulePackMemMu.RUnlock()
		return out
	}
	rulePackMemMu.RUnlock()

	if s.store != nil {
		raw, err := s.store.GetSetting(ctx, sqlLintRulePacksSettingKey)
		if err == nil && strings.TrimSpace(raw) != "" {
			var packs []TeamRulePack
			if json.Unmarshal([]byte(raw), &packs) == nil {
				return packs
			}
		}
		return []TeamRulePack{}
	}
	return []TeamRulePack{}
}

func (s *Server) saveTeamRulePacks(ctx context.Context, packs []TeamRulePack) error {
	if s.store != nil {
		encoded, err := json.Marshal(packs)
		if err != nil {
			return err
		}
		if err := s.store.SetSetting(ctx, sqlLintRulePacksSettingKey, string(encoded)); err != nil {
			return err
		}
	}
	rulePackMemMu.Lock()
	rulePackMemCache = make([]TeamRulePack, len(packs))
	copy(rulePackMemCache, packs)
	rulePackMemInit = true
	rulePackMemMu.Unlock()
	return nil
}

func (s *Server) activeTeamRulePackContent(ctx context.Context) string {
	packs := s.loadTeamRulePacks(ctx)
	for _, p := range packs {
		if p.Enabled && strings.TrimSpace(p.Content) != "" {
			return p.Content
		}
	}
	return ""
}

// isSafeExplainOnlySQL ensures live EXPLAIN execution only runs against a single read-only query.
func isSafeExplainOnlySQL(sqlText string) bool {
	s := strings.TrimSpace(sqlText)
	for s != "" {
		if strings.HasPrefix(s, "--") {
			if idx := strings.IndexByte(s, '\n'); idx >= 0 {
				s = strings.TrimSpace(s[idx+1:])
				continue
			}
			return false
		}
		if strings.HasPrefix(s, "/*") {
			if idx := strings.Index(s[2:], "*/"); idx >= 0 {
				s = strings.TrimSpace(s[idx+4:])
				continue
			}
			return false
		}
		break
	}
	// Trim a single trailing semicolon; reject embedded statement separators.
	s = strings.TrimSpace(strings.TrimSuffix(strings.TrimSpace(s), ";"))
	if s == "" || strings.Contains(s, ";") {
		return false
	}
	up := strings.ToUpper(s)
	if strings.HasPrefix(up, "SELECT ") || strings.HasPrefix(up, "SELECT\n") || strings.HasPrefix(up, "SELECT\t") {
		return true
	}
	if strings.HasPrefix(up, "WITH ") || strings.HasPrefix(up, "WITH\n") || strings.HasPrefix(up, "WITH\t") {
		// Guard against data-modifying CTEs (e.g. WITH d AS (DELETE ...)).
		for _, kw := range []string{"INSERT ", "UPDATE ", "DELETE ", "MERGE ", "DROP ", "ALTER ", "TRUNCATE ", "CREATE "} {
			if strings.Contains(up, kw) {
				return false
			}
		}
		return true
	}
	return false
}

func (s *Server) handleSQLKernelExplainCalibrate(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Dialect     string             `json:"dialect"`
		SQL         string             `json:"sql"`
		ExplainText string             `json:"explainText"`
		AssetID     string             `json:"assetId"`
		Database    string             `json:"database"`
		Schema      string             `json:"schema"`
		Analyze     bool               `json:"analyze"`
		Catalog     *sqlkernel.Catalog `json:"catalog,omitempty"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}

	explainText := strings.TrimSpace(req.ExplainText)
	dialect := strings.TrimSpace(req.Dialect)
	if explainText == "" {
		if strings.TrimSpace(req.AssetID) == "" || strings.TrimSpace(req.SQL) == "" {
			writeError(w, http.StatusBadRequest, "bad_request", "需要提供 explainText，或同时提供 assetId 和只读 SELECT/WITH sql")
			return
		}
		if !isSafeExplainOnlySQL(req.SQL) {
			writeError(w, http.StatusBadRequest, "unsafe_sql", "EXPLAIN 校准仅允许单条只读 SELECT/WITH 查询，禁止执行变更语句")
			return
		}
		asset, ok := s.loadAuthorizedAssetScope(w, r, req.AssetID, req.Database, req.Schema, "")
		if !ok {
			return
		}
		if dialect == "" {
			dialect = asset.DriverKey
		}
		prof, err := s.inspection.BuildWorkerProfile(asset)
		if err != nil {
			writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
			return
		}
		prof.ReadOnly = worker.EffectiveReadOnly(asset.DriverKey, true)
		p, _ := rbac.FromContext(r.Context())
		userID := ""
		if p != nil {
			userID = p.User.ID
		}
		res, err := s.worker.Explain(r.Context(), worker.ExplainParams{
			RequestID:    db.NewUUIDv7(),
			TenantUserID: userID,
			Profile:      prof,
			Database:     firstString(req.Database, asset.DBName),
			Schema:       req.Schema,
			SQL:          req.SQL,
			Analyze:      req.Analyze,
		})
		if err != nil {
			writeError(w, http.StatusBadGateway, "worker_explain_failed", enrichWorkerError(asset, err))
			return
		}
		explainText = strings.TrimSpace(res.PlanText)
		if explainText == "" && len(res.Rows) > 0 {
			explainText = renderTabularExplainText(res.Columns, res.Rows)
		}
	}

	k := sqlkernel.Default()
	resp, err := k.ExplainCalibrate(sqlkernel.ExplainFeedbackRequest{
		Dialect:     firstString(dialect, "postgresql"),
		SQL:         req.SQL,
		ExplainText: explainText,
		Catalog:     req.Catalog,
	})
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"engine":            resp.Engine,
		"ok":                resp.OK,
		"abiVersion":        resp.ABIVersion,
		"dialect":           resp.Dialect,
		"parsed":            resp.Parsed,
		"analyzeData":       resp.AnalyzeData,
		"hasActualStats":    resp.HasActualStats,
		"joinFeedbackCount": resp.JoinFeedbackCount,
		"beforeCost":        resp.BeforeCost,
		"afterCost":         resp.AfterCost,
		"beforeTotalCost":   resp.BeforeTotalCost,
		"afterTotalCost":    resp.AfterTotalCost,
		"calibratedNodes":   resp.CalibratedNodes,
		"compatible":        resp.Compatible,
		"summary":           resp.Summary,
		"findings":          resp.Findings,
		"drifts":            resp.Drifts,
		"beforePlan":        resp.BeforePlan,
		"afterPlan":         resp.AfterPlan,
		"suggestions":       resp.Suggestions,
		"calibratedTables":  resp.CalibratedTables,
		"explainText":       explainText,
		"error":             resp.Error,
	})
}

func (s *Server) handleGetSQLRulePacks(w http.ResponseWriter, r *http.Request) {
	packs := s.loadTeamRulePacks(r.Context())
	k := sqlkernel.Default()
	writeJSON(w, http.StatusOK, map[string]any{
		"packs":     packs,
		"available": k.Available(),
	})
}

func (s *Server) handlePutSQLRulePacks(w http.ResponseWriter, r *http.Request) {
	var body struct {
		Packs []TeamRulePack `json:"packs"`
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
	k := sqlkernel.Default()
	cleaned := make([]TeamRulePack, 0, len(body.Packs))
	for _, pack := range body.Packs {
		pack.ID = firstString(strings.TrimSpace(pack.ID), db.NewUUIDv7())
		pack.Name = firstString(strings.TrimSpace(pack.Name), "未命名规则包")
		pack.Format = strings.ToLower(strings.TrimSpace(pack.Format))
		if pack.Format != "json" && pack.Format != "yaml" {
			if strings.HasPrefix(strings.TrimSpace(pack.Content), "{") {
				pack.Format = "json"
			} else {
				pack.Format = "yaml"
			}
		}
		if strings.TrimSpace(pack.Content) != "" {
			vr, err := k.ValidateRulePack(sqlkernel.ValidateRulePackRequest{RulePack: pack.Content})
			if err != nil {
				writeError(w, http.StatusInternalServerError, "rule_pack_validate_failed", err.Error())
				return
			}
			if !vr.Valid {
				writeError(w, http.StatusBadRequest, "invalid_rule_pack", pack.Name+": "+vr.Error)
				return
			}
		}
		pack.UpdatedAt = now
		pack.UpdatedBy = updatedBy
		cleaned = append(cleaned, pack)
	}
	if err := s.saveTeamRulePacks(r.Context(), cleaned); err != nil {
		writeError(w, http.StatusInternalServerError, "save_rule_packs_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"ok":    true,
		"packs": cleaned,
	})
}

func (s *Server) handleValidateSQLRulePack(w http.ResponseWriter, r *http.Request) {
	var body struct {
		RulePack string `json:"rulePack"`
		Content  string `json:"content"`
	}
	if err := decodeJSON(r, &body); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	raw := firstString(body.RulePack, body.Content)
	resp, err := sqlkernel.Default().ValidateRulePack(sqlkernel.ValidateRulePackRequest{
		RulePack: raw,
	})
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, resp)
}

func (s *Server) handleSQLKernelRefactor(w http.ResponseWriter, r *http.Request) {
	var req sqlkernel.RefactorRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.SQL) == "" {
		writeError(w, http.StatusBadRequest, "empty_sql", "SQL 不能为空")
		return
	}
	resp, err := sqlkernel.Default().Refactor(req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, resp)
}
