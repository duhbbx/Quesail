package httpapi

import (
	"context"
	"encoding/json"
	"fmt"
	"math"
	"net/http"
	"strconv"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

const (
	dqcRulesSettingKey = "dqc_rules_v1"
	dqcRunsSettingKey  = "dqc_runs_v1"
)

// DQCRule defines a scheduled or manual data quality assertion.
type DQCRule struct {
	ID            string   `json:"id"`
	Name          string   `json:"name"`
	Enabled       bool     `json:"enabled"`
	AssetID       string   `json:"assetId"`
	Database      string   `json:"database,omitempty"`
	Schema        string   `json:"schema,omitempty"`
	TableName     string   `json:"tableName"`
	ColumnName    string   `json:"columnName,omitempty"`
	RuleType      string   `json:"ruleType"` // not_null | unique | row_count_drift | range | freshness | custom_sql
	Threshold     float64  `json:"threshold"`
	MinVal        *float64 `json:"minVal,omitempty"`
	MaxVal        *float64 `json:"maxVal,omitempty"`
	MaxDelayHours int      `json:"maxDelayHours,omitempty"`
	CustomSQL     string   `json:"customSql,omitempty"`
	CronExpr      string   `json:"cronExpr,omitempty"`
	Severity      string   `json:"severity"` // error | warning
	Owner         string   `json:"owner,omitempty"`
	LastStatus    string   `json:"lastStatus,omitempty"` // pass | fail | error
	LastValue     *float64 `json:"lastValue,omitempty"`
	LastMessage   string   `json:"lastMessage,omitempty"`
	LastRunMs     int64    `json:"lastRunMs,omitempty"`
}

// DQCRunRecord captures one execution result of a DQC rule.
type DQCRunRecord struct {
	ID            string   `json:"id"`
	RuleID        string   `json:"ruleId"`
	RuleName      string   `json:"ruleName"`
	AssetID       string   `json:"assetId"`
	TableName     string   `json:"tableName"`
	Status        string   `json:"status"` // pass | fail | error
	MeasuredValue *float64 `json:"measuredValue,omitempty"`
	BaselineValue *float64 `json:"baselineValue,omitempty"`
	Message       string   `json:"message"`
	ExecutedSQL   string   `json:"executedSql"`
	DurationMs    int64    `json:"durationMs"`
	CreatedMs     int64    `json:"createdMs"`
}

func (s *Server) registerDataQualityRoutes(mux *http.ServeMux) {
	mux.HandleFunc("GET /api/v1/dqc/rules", s.rbac.Middleware("query:read", s.handleListDQCRules))
	mux.HandleFunc("POST /api/v1/dqc/rules", s.rbac.Middleware("query:read", s.handleSaveDQCRule))
	mux.HandleFunc("DELETE /api/v1/dqc/rules/{id}", s.rbac.Middleware("query:read", s.handleDeleteDQCRule))
	mux.HandleFunc("POST /api/v1/dqc/rules/{id}/run", s.rbac.Middleware("query:read", s.handleRunDQCRule))
	mux.HandleFunc("GET /api/v1/dqc/runs", s.rbac.Middleware("query:read", s.handleListDQCRuns))
}

func (s *Server) loadDQCRules(ctx context.Context) []DQCRule {
	if s.store == nil {
		return []DQCRule{}
	}
	raw, err := s.store.GetSetting(ctx, dqcRulesSettingKey)
	if err != nil || strings.TrimSpace(raw) == "" {
		return []DQCRule{}
	}
	var out []DQCRule
	if err := json.Unmarshal([]byte(raw), &out); err != nil {
		return []DQCRule{}
	}
	return out
}

func (s *Server) saveDQCRules(ctx context.Context, list []DQCRule) error {
	raw, err := json.Marshal(list)
	if err != nil {
		return err
	}
	return s.store.SetSetting(ctx, dqcRulesSettingKey, string(raw))
}

func (s *Server) loadDQCRuns(ctx context.Context) []DQCRunRecord {
	if s.store == nil {
		return []DQCRunRecord{}
	}
	raw, err := s.store.GetSetting(ctx, dqcRunsSettingKey)
	if err != nil || strings.TrimSpace(raw) == "" {
		return []DQCRunRecord{}
	}
	var out []DQCRunRecord
	if err := json.Unmarshal([]byte(raw), &out); err != nil {
		return []DQCRunRecord{}
	}
	return out
}

func (s *Server) dqcFailingTables(ctx context.Context) map[string]int {
	res := map[string]int{}
	for _, r := range s.loadDQCRules(ctx) {
		if r.Enabled && r.LastStatus == "fail" {
			key := strings.ToLower(r.AssetID + ":" + r.TableName)
			res[key]++
		}
	}
	return res
}

func buildDQCAssertionSQL(rule DQCRule) string {
	tbl := rule.TableName
	if strings.TrimSpace(rule.Schema) != "" {
		tbl = rule.Schema + "." + rule.TableName
	}
	col := strings.TrimSpace(rule.ColumnName)
	switch rule.RuleType {
	case "not_null":
		return fmt.Sprintf("SELECT COUNT(*) AS total_cnt, SUM(CASE WHEN %s IS NULL THEN 1 ELSE 0 END) AS null_cnt FROM %s", col, tbl)
	case "unique":
		return fmt.Sprintf("SELECT COUNT(*) - COUNT(DISTINCT %s) AS dup_cnt FROM %s", col, tbl)
	case "row_count_drift":
		return fmt.Sprintf("SELECT COUNT(*) AS row_cnt FROM %s", tbl)
	case "range":
		minV := 0.0
		maxV := 1e12
		if rule.MinVal != nil {
			minV = *rule.MinVal
		}
		if rule.MaxVal != nil {
			maxV = *rule.MaxVal
		}
		return fmt.Sprintf("SELECT COUNT(*) AS out_of_range FROM %s WHERE %s < %v OR %s > %v", tbl, col, minV, col, maxV)
	case "freshness":
		return fmt.Sprintf("SELECT MAX(%s) AS latest_ts FROM %s", col, tbl)
	case "custom_sql":
		return rule.CustomSQL
	default:
		return fmt.Sprintf("SELECT COUNT(*) AS cnt FROM %s", tbl)
	}
}

func anyToFloat(v any) float64 {
	switch x := v.(type) {
	case float64:
		return x
	case float32:
		return float64(x)
	case int:
		return float64(x)
	case int64:
		return float64(x)
	case string:
		n, _ := strconv.ParseFloat(strings.TrimSpace(x), 64)
		return n
	default:
		return 0
	}
}

func (s *Server) handleListDQCRules(w http.ResponseWriter, r *http.Request) {
	rules := s.loadDQCRules(r.Context())
	assetFilter := strings.TrimSpace(r.URL.Query().Get("assetId"))
	out := make([]DQCRule, 0, len(rules))
	passCount, failCount := 0, 0
	for _, rl := range rules {
		if assetFilter != "" && rl.AssetID != assetFilter {
			continue
		}
		if rl.LastStatus == "pass" {
			passCount++
		} else if rl.LastStatus == "fail" {
			failCount++
		}
		out = append(out, rl)
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"items": out,
		"summary": map[string]any{
			"total": len(out),
			"pass":  passCount,
			"fail":  failCount,
		},
	})
}

func (s *Server) handleSaveDQCRule(w http.ResponseWriter, r *http.Request) {
	var req DQCRule
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	req.Name = strings.TrimSpace(req.Name)
	req.TableName = strings.TrimSpace(req.TableName)
	if req.Name == "" || req.TableName == "" || req.AssetID == "" {
		writeError(w, http.StatusBadRequest, "bad_request", "规则名称、数据源和目标表均为必填")
		return
	}
	if req.RuleType == "" {
		req.RuleType = "not_null"
	}
	if req.RuleType == "row_count_drift" && req.Threshold <= 0 {
		req.Threshold = 30
	}
	if req.Severity != "error" && req.Severity != "warning" {
		req.Severity = "error"
	}
	if req.CronExpr == "" {
		req.CronExpr = "0 2 * * *"
	}

	rules := s.loadDQCRules(r.Context())
	updated := false
	for i := range rules {
		if req.ID != "" && rules[i].ID == req.ID {
			req.LastStatus = rules[i].LastStatus
			req.LastValue = rules[i].LastValue
			req.LastMessage = rules[i].LastMessage
			req.LastRunMs = rules[i].LastRunMs
			rules[i] = req
			updated = true
			break
		}
	}
	if !updated {
		req.ID = db.NewUUIDv7()
		rules = append([]DQCRule{req}, rules...)
	}
	if err := s.saveDQCRules(r.Context(), rules); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"item": req})
}

func (s *Server) handleDeleteDQCRule(w http.ResponseWriter, r *http.Request) {
	id := strings.TrimSpace(r.PathValue("id"))
	rules := s.loadDQCRules(r.Context())
	next := make([]DQCRule, 0, len(rules))
	for _, rl := range rules {
		if rl.ID != id {
			next = append(next, rl)
		}
	}
	if err := s.saveDQCRules(r.Context(), next); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true})
}

func (s *Server) handleRunDQCRule(w http.ResponseWriter, r *http.Request) {
	id := strings.TrimSpace(r.PathValue("id"))
	rules := s.loadDQCRules(r.Context())
	idx := -1
	for i := range rules {
		if rules[i].ID == id {
			idx = i
			break
		}
	}
	if idx < 0 {
		writeError(w, http.StatusNotFound, "not_found", "DQC 规则不存在")
		return
	}
	rule := rules[idx]
	asset, ok := s.loadAuthorizedAsset(w, r, rule.AssetID, "", "")
	if !ok {
		return
	}

	sqlText := buildDQCAssertionSQL(rule)
	start := time.Now()
	run := DQCRunRecord{
		ID:          db.NewUUIDv7(),
		RuleID:      rule.ID,
		RuleName:    rule.Name,
		AssetID:     rule.AssetID,
		TableName:   rule.TableName,
		ExecutedSQL: sqlText,
		CreatedMs:   start.UnixMilli(),
	}

	if s.worker == nil {
		run.Status = "error"
		run.Message = "worker 未启动，无法执行断言查询"
	} else {
		prof, err := s.inspection.BuildWorkerProfile(asset)
		if err != nil {
			run.Status = "error"
			run.Message = "凭据解密失败: " + err.Error()
		} else {
			ctx, cancel := context.WithTimeout(r.Context(), 10*time.Second)
			qr, qErr := s.worker.Query(ctx, worker.QueryParams{
				Profile:  prof,
				Database: firstString(rule.Database, asset.DBName),
				Schema:   rule.Schema,
				SQL:      sqlText,
				Limits:   worker.QueryLimits{MaxRows: 10},
			})
			cancel()
			if qErr != nil {
				run.Status = "error"
				run.Message = qErr.Error()
			} else if len(qr.Rows) == 0 || len(qr.Rows[0]) == 0 {
				run.Status = "pass"
				run.Message = "未返回异常行"
			} else {
				switch rule.RuleType {
				case "not_null":
					total := anyToFloat(qr.Rows[0][0])
					nulls := 0.0
					if len(qr.Rows[0]) > 1 {
						nulls = anyToFloat(qr.Rows[0][1])
					}
					rate := 0.0
					if total > 0 {
						rate = (nulls / total) * 100
					}
					run.MeasuredValue = &rate
					if rate > rule.Threshold {
						run.Status = "fail"
						run.Message = fmt.Sprintf("空值率 %.2f%% 超过阈值 %.2f%%", rate, rule.Threshold)
					} else {
						run.Status = "pass"
						run.Message = fmt.Sprintf("空值率 %.2f%%（阈值 %.2f%%）", rate, rule.Threshold)
					}
				case "row_count_drift":
					cnt := anyToFloat(qr.Rows[0][0])
					run.MeasuredValue = &cnt
					if rule.LastValue != nil && *rule.LastValue > 0 {
						base := *rule.LastValue
						run.BaselineValue = &base
						pct := math.Abs(cnt-base) / base * 100
						if pct > rule.Threshold {
							run.Status = "fail"
							run.Message = fmt.Sprintf("行数 %.0f 较基线 %.0f 波动 %.1f%%（阈值 ±%.1f%%）", cnt, base, pct, rule.Threshold)
						} else {
							run.Status = "pass"
							run.Message = fmt.Sprintf("行数 %.0f 较基线 %.0f 波动 %.1f%% 正常", cnt, base, pct)
						}
					} else {
						run.Status = "pass"
						run.Message = fmt.Sprintf("首次基线行数采集成功：%.0f", cnt)
					}
				case "freshness":
					run.Status = "pass"
					run.Message = fmt.Sprintf("最新时间戳：%v", qr.Rows[0][0])
				default:
					val := anyToFloat(qr.Rows[0][0])
					run.MeasuredValue = &val
					if val > rule.Threshold {
						run.Status = "fail"
						run.Message = fmt.Sprintf("异常值 %.2f 超过阈值 %.2f", val, rule.Threshold)
					} else {
						run.Status = "pass"
						run.Message = fmt.Sprintf("校验通过（实测 %.2f，阈值 %.2f）", val, rule.Threshold)
					}
				}
			}
		}
	}
	run.DurationMs = time.Since(start).Milliseconds()

	rules[idx].LastStatus = run.Status
	rules[idx].LastMessage = run.Message
	rules[idx].LastRunMs = run.CreatedMs
	if run.MeasuredValue != nil {
		rules[idx].LastValue = run.MeasuredValue
	}
	_ = s.saveDQCRules(r.Context(), rules)

	runs := append([]DQCRunRecord{run}, s.loadDQCRuns(r.Context())...)
	if len(runs) > 200 {
		runs = runs[:200]
	}
	rawRuns, _ := json.Marshal(runs)
	_ = s.store.SetSetting(r.Context(), dqcRunsSettingKey, string(rawRuns))

	writeJSON(w, http.StatusOK, map[string]any{"run": run, "rule": rules[idx]})
}

func (s *Server) handleListDQCRuns(w http.ResponseWriter, r *http.Request) {
	ruleFilter := strings.TrimSpace(r.URL.Query().Get("ruleId"))
	assetFilter := strings.TrimSpace(r.URL.Query().Get("assetId"))
	runs := s.loadDQCRuns(r.Context())
	out := make([]DQCRunRecord, 0, len(runs))
	for _, rn := range runs {
		if ruleFilter != "" && rn.RuleID != ruleFilter {
			continue
		}
		if assetFilter != "" && rn.AssetID != assetFilter {
			continue
		}
		out = append(out, rn)
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": out})
}
