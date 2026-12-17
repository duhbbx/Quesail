package httpapi

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"regexp"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

const aiConfigSettingKey = "ai_assistant_config"

type storedAIConfig struct {
	Provider    string `json:"provider"`
	BaseURL     string `json:"baseUrl"`
	Model       string `json:"model"`
	APIKeyEnc   string `json:"apiKeyEnc,omitempty"`
	Temperature float64 `json:"temperature"`
}

func (s *Server) loadAIConfig(ctx context.Context) storedAIConfig {
	cfg := storedAIConfig{
		Provider:    "openai-compatible",
		BaseURL:     "",
		Model:       "gpt-4o-mini",
		Temperature: 0.2,
	}
	raw, err := s.store.GetSetting(ctx, aiConfigSettingKey)
	if err == nil && raw != "" {
		_ = json.Unmarshal([]byte(raw), &cfg)
	}
	return cfg
}

func canConfigureAI(p *rbac.Principal) bool {
	return p != nil && (p.IsSuperAdmin || p.HasCapability("settings:manage") || p.HasCapability("ai:configure"))
}

func (s *Server) handleGetAIConfig(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	canConfigure := canConfigureAI(p)
	cfg := s.loadAIConfig(r.Context())
	baseURL := cfg.BaseURL
	if !canConfigure {
		baseURL = ""
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"provider":     cfg.Provider,
		"baseUrl":      baseURL,
		"model":        cfg.Model,
		"temperature":  cfg.Temperature,
		"hasApiKey":    cfg.APIKeyEnc != "",
		"canConfigure": canConfigure,
	})
}

func (s *Server) handlePutAIConfig(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canConfigureAI(p) {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员或已授权用户可修改 AI 助手配置")
		return
	}
	var req struct {
		Provider    string  `json:"provider"`
		BaseURL     string  `json:"baseUrl"`
		Model       string  `json:"model"`
		APIKey      string  `json:"apiKey"`
		Temperature float64 `json:"temperature"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	cur := s.loadAIConfig(r.Context())
	if req.Provider != "" {
		cur.Provider = req.Provider
	}
	cur.BaseURL = strings.TrimRight(strings.TrimSpace(req.BaseURL), "/")
	if req.Model != "" {
		cur.Model = strings.TrimSpace(req.Model)
	}
	if req.Temperature >= 0 && req.Temperature <= 1.5 {
		cur.Temperature = req.Temperature
	}
	if strings.TrimSpace(req.APIKey) != "" {
		enc, err := s.vault.Encrypt([]byte(strings.TrimSpace(req.APIKey)))
		if err != nil {
			writeError(w, http.StatusInternalServerError, "encrypt_failed", err.Error())
			return
		}
		cur.APIKeyEnc = enc
	}
	b, _ := json.Marshal(cur)
	if err := s.store.SetSetting(r.Context(), aiConfigSettingKey, string(b)); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"provider":     cur.Provider,
		"baseUrl":      cur.BaseURL,
		"model":        cur.Model,
		"temperature":  cur.Temperature,
		"hasApiKey":    cur.APIKeyEnc != "",
		"canConfigure": true,
	})
}

var fencedSQLRe = regexp.MustCompile("(?s)```(?:sql)?\\s*(.+?)\\s*```")

func extractSQLBlock(reply string) string {
	m := fencedSQLRe.FindStringSubmatch(reply)
	if len(m) >= 2 {
		return strings.TrimSpace(m[1])
	}
	return ""
}

func buildLocalCopilotReply(mode, dialect, prompt, currentSQL, errorText, schemaSummary string) (string, string) {
	drv := firstString(dialect, "sql")
	upSQL := strings.ToUpper(currentSQL)
	switch mode {
	case "optimize":
		var notes []string
		if strings.Contains(upSQL, "SELECT *") {
			notes = append(notes, "- **避免 `SELECT *`**：显式列举业务所需字段，可启用覆盖索引并减少网络传输。")
		}
		if strings.Contains(upSQL, "LIKE '%") || strings.Contains(upSQL, "LIKE \"%") {
			notes = append(notes, "- **前导通配符 `LIKE '%...'`**：无法使用 B-Tree 索引；若为全文/模糊搜索，建议改为前缀匹配或接入 PG `pg_trgm` / Elasticsearch。")
		}
		if (strings.Contains(upSQL, "UPDATE ") || strings.Contains(upSQL, "DELETE ")) && !strings.Contains(upSQL, " WHERE ") {
			notes = append(notes, "- **高危警告**：检测到无 `WHERE` 条件的全表更新/删除，请务必补充主键或索引条件并使用事务回滚保护。")
		}
		if !strings.Contains(upSQL, "LIMIT") && !strings.Contains(upSQL, "ROWNUM") && !strings.Contains(upSQL, "TOP ") && strings.Contains(upSQL, "SELECT ") {
			notes = append(notes, "- **分页上限保护**：大表查询建议追加 `LIMIT 100`（或 Oracle/DM `FETCH FIRST 100 ROWS ONLY`）防止结果集内存膨胀。")
		}
		if len(notes) == 0 {
			notes = append(notes, "- **执行计划检查**：建议使用工具栏 `EXPLAIN` 确认热点过滤列和 `JOIN` 关联列均存在复合索引，且类型一致避免隐式转换。")
		}
		return fmt.Sprintf("基于 **%s** 方言对当前 SQL 的本地智能审查建议：\n\n%s", strings.ToUpper(drv), strings.Join(notes, "\n")), ""

	case "fix_error":
		errLow := strings.ToLower(errorText)
		hint := "请检查表名/列名大小写、目标库引号规则及字段类型是否兼容。"
		if strings.Contains(errLow, "ora-00942") || strings.Contains(errLow, "does not exist") || strings.Contains(errLow, "无效的表或视图") {
			hint = "目标对象不存在或大小写引号敏感（Oracle/达梦未加双引号时默认转为大写），请核对 Schema 前缀与双引号标识。"
		} else if strings.Contains(errLow, "syntax error") || strings.Contains(errLow, "语法错误") {
			hint = "语法与当前目标方言不匹配，例如 `LIMIT` vs `TOP` / `FETCH FIRST`、或 `AUTO_INCREMENT` vs `SERIAL` / `IDENTITY`。"
		} else if strings.Contains(errLow, "permission") || strings.Contains(errLow, "denied") {
			hint = "当前数据库账号权限不足或被平台策略拦阻，请转为审批工单由 DBA 执行。"
		}
		fixedSQL := currentSQL
		if strings.TrimSpace(fixedSQL) != "" && !strings.Contains(upSQL, "LIMIT") && strings.Contains(upSQL, "SELECT ") {
			fixedSQL = strings.TrimRight(strings.TrimSpace(fixedSQL), ";") + "\nLIMIT 100;"
		}
		return fmt.Sprintf("错误诊断分析（%s）：\n- %s\n\n原始报错：`%s`", strings.ToUpper(drv), hint, firstString(errorText, "未提供具体报错文本")), fixedSQL

	case "explain":
		return fmt.Sprintf("SQL 结构解读（%s）：\n- 语句长度：%d 字符\n- 涉及操作：包含 %s\n- 提示：可点击工具栏「结构导航」快速跳转，或点击「EXPLAIN」查看实际执行计划树。",
			strings.ToUpper(drv), len(currentSQL),
			func() string {
				var ops []string
				for _, kw := range []string{"SELECT", "JOIN", "GROUP BY", "ORDER BY", "INSERT", "UPDATE", "DELETE", "CREATE", "ALTER"} {
					if strings.Contains(upSQL, kw) {
						ops = append(ops, kw)
					}
				}
				if len(ops) == 0 {
					return "常规语句"
				}
				return strings.Join(ops, " / ")
			}(),
		), ""

	default:
		// generate_sql / chat
		lowPrompt := strings.ToLower(prompt)
		targetTable := "orders"
		if schemaSummary != "" {
			lines := strings.Split(schemaSummary, "\n")
			for _, ln := range lines {
				ln = strings.TrimSpace(ln)
				if ln != "" {
					tblPart := strings.SplitN(ln, "(", 2)[0]
					tblPart = strings.TrimSpace(tblPart)
					if tblPart != "" {
						targetTable = tblPart
						if strings.Contains(lowPrompt, strings.ToLower(tblPart)) {
							break
						}
					}
				}
			}
		}
		gen := fmt.Sprintf("SELECT *\nFROM %s\nLIMIT 100;", targetTable)
		if strings.Contains(lowPrompt, "统计") || strings.Contains(lowPrompt, "汇总") || strings.Contains(lowPrompt, "count") || strings.Contains(lowPrompt, "sum") {
			gen = fmt.Sprintf("SELECT COUNT(*) AS total_rows\nFROM %s;", targetTable)
		}
		msg := fmt.Sprintf("已结合当前 **%s** 上下文为你生成 SQL 草案（未配置外部大模型 API Key，已使用内置 SQL Copilot 生成；可在右上角「模型设置」接入 OpenAI / DeepSeek / 通义 / 本地 Ollama）：", strings.ToUpper(drv))
		return msg, gen
	}
}

func (s *Server) handleAIChat(w http.ResponseWriter, r *http.Request) {
	var req struct {
		AssetID       string `json:"assetId"`
		Database      string `json:"database"`
		Mode          string `json:"mode"` // chat | generate_sql | explain | optimize | fix_error
		Prompt        string `json:"prompt"`
		CurrentSQL    string `json:"currentSql"`
		ErrorText     string `json:"errorText"`
		SchemaSummary string `json:"schemaSummary"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}

	dialect := "postgresql"
	if req.AssetID != "" {
		if asset, err := s.store.GetAssetByID(r.Context(), req.AssetID); err == nil {
			dialect = asset.DriverKey
		}
	}

	cfg := s.loadAIConfig(r.Context())
	if cfg.BaseURL != "" && (cfg.APIKeyEnc != "" || strings.Contains(strings.ToLower(cfg.BaseURL), "localhost") || strings.Contains(cfg.BaseURL, "127.0.0.1") || strings.Contains(cfg.BaseURL, "ollama")) {
		var apiKey string
		if cfg.APIKeyEnc != "" {
			if rawKey, err := s.vault.Decrypt(cfg.APIKeyEnc); err == nil {
				apiKey = string(rawKey)
			}
		}
		sysPrompt := fmt.Sprintf("你是 Quesail 数据库平台的资深 DBA 与 SQL 助手。当前目标方言：%s，数据库：%s。请用简洁中文回答；如果给出了可执行 SQL，请放在 ```sql 代码块中。\n已知表结构摘要：\n%s",
			dialect, firstString(req.Database, "-"), truncateStr(req.SchemaSummary, 3000))
		userPrompt := fmt.Sprintf("模式：%s\n用户需求：%s\n\n当前 SQL：\n%s\n\n报错信息：\n%s",
			firstString(req.Mode, "chat"), req.Prompt, truncateStr(req.CurrentSQL, 3000), truncateStr(req.ErrorText, 1200))

		payload, _ := json.Marshal(map[string]any{
			"model":       firstString(cfg.Model, "gpt-4o-mini"),
			"temperature": cfg.Temperature,
			"messages": []map[string]string{
				{"role": "system", "content": sysPrompt},
				{"role": "user", "content": userPrompt},
			},
		})
		httpReq, err := http.NewRequestWithContext(r.Context(), http.MethodPost, cfg.BaseURL+"/chat/completions", bytes.NewReader(payload))
		if err == nil {
			httpReq.Header.Set("Content-Type", "application/json")
			if apiKey != "" {
				httpReq.Header.Set("Authorization", "Bearer "+apiKey)
			}
			cli := &http.Client{Timeout: 35 * time.Second}
			resp, err := cli.Do(httpReq)
			if err == nil {
				defer resp.Body.Close()
				body, _ := io.ReadAll(io.LimitReader(resp.Body, 512*1024))
				if resp.StatusCode >= 200 && resp.StatusCode < 300 {
					var llmRes struct {
						Choices []struct {
							Message struct {
								Content string `json:"content"`
							} `json:"message"`
						} `json:"choices"`
					}
					if json.Unmarshal(body, &llmRes) == nil && len(llmRes.Choices) > 0 {
						replyText := llmRes.Choices[0].Message.Content
						writeJSON(w, http.StatusOK, map[string]any{
							"reply":        replyText,
							"suggestedSql": extractSQLBlock(replyText),
							"provider":     cfg.Model,
						})
						return
					}
				}
			}
		}
	}

	reply, suggestedSQL := buildLocalCopilotReply(req.Mode, dialect, req.Prompt, req.CurrentSQL, req.ErrorText, req.SchemaSummary)
	writeJSON(w, http.StatusOK, map[string]any{
		"reply":        reply,
		"suggestedSql": suggestedSQL,
		"provider":     "quesail-builtin-copilot",
	})
}
