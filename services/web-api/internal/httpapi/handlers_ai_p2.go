package httpapi

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"sort"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/ticket"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

// ---------------- Business Glossary / SQL RAG ----------------

func (s *Server) handleListAIGlossary(w http.ResponseWriter, r *http.Request) {
	assetID := r.URL.Query().Get("assetId")
	q := r.URL.Query().Get("q")
	enabledOnly := r.URL.Query().Get("enabledOnly") == "true"
	items, err := s.store.ListAIGlossaryEntries(r.Context(), assetID, q, enabledOnly)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleUpsertAIGlossary(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canConfigureAI(p) {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员可维护业务词典与 SQL 知识库")
		return
	}
	var req struct {
		ID         string `json:"id"`
		Term       string `json:"term"`
		Aliases    string `json:"aliases"`
		Category   string `json:"category"`
		Definition string `json:"definition"`
		SQLSnippet string `json:"sqlSnippet"`
		AssetID    string `json:"assetId"`
		Tags       string `json:"tags"`
		Enabled    *bool  `json:"enabled"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.Term) == "" || strings.TrimSpace(req.Definition) == "" {
		writeError(w, http.StatusBadRequest, "missing_fields", "术语名称与定义不能为空")
		return
	}
	enabled := true
	if req.Enabled != nil {
		enabled = *req.Enabled
	}
	saved, err := s.store.UpsertAIGlossaryEntry(r.Context(), db.AIGlossaryEntry{
		ID:         strings.TrimSpace(req.ID),
		Term:       strings.TrimSpace(req.Term),
		Aliases:    strings.TrimSpace(req.Aliases),
		Category:   firstString(strings.TrimSpace(req.Category), "term"),
		Definition: strings.TrimSpace(req.Definition),
		SQLSnippet: strings.TrimSpace(req.SQLSnippet),
		AssetID:    strings.TrimSpace(req.AssetID),
		Tags:       strings.TrimSpace(req.Tags),
		Enabled:    enabled,
		CreatedBy:  p.User.Username,
	})
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"item": saved})
}

func (s *Server) handleDeleteAIGlossary(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canConfigureAI(p) {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员可删除业务词典条目")
		return
	}
	if err := s.store.DeleteAIGlossaryEntry(r.Context(), strings.TrimSpace(r.PathValue("entryId"))); err != nil {
		writeError(w, http.StatusInternalServerError, "delete_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true})
}

func (s *Server) matchGlossaryForPrompt(ctx context.Context, assetID, text string, maxItems int) []db.AIGlossaryEntry {
	if s.store == nil || maxItems <= 0 {
		return nil
	}
	all, err := s.store.ListAIGlossaryEntries(ctx, assetID, "", true)
	if err != nil || len(all) == 0 {
		return nil
	}
	lowCorpus := strings.ToLower(text)
	type scored struct {
		entry db.AIGlossaryEntry
		score int
	}
	var hits []scored
	for _, e := range all {
		score := 0
		if strings.TrimSpace(e.Term) != "" && strings.Contains(lowCorpus, strings.ToLower(e.Term)) {
			score += 10
		}
		for _, part := range strings.Split(e.Aliases, ",") {
			p := strings.ToLower(strings.TrimSpace(part))
			if p != "" && strings.Contains(lowCorpus, p) {
				score += 6
			}
		}
		for _, part := range strings.Split(e.Tags, ",") {
			p := strings.ToLower(strings.TrimSpace(part))
			if p != "" && strings.Contains(lowCorpus, p) {
				score += 3
			}
		}
		if e.Category == "sql_rule" && score == 0 {
			score = 1
		}
		if e.AssetID != "" && e.AssetID == assetID && score > 0 {
			score += 2
		}
		if score > 0 {
			hits = append(hits, scored{entry: e, score: score})
		}
	}
	sort.SliceStable(hits, func(i, j int) bool { return hits[i].score > hits[j].score })
	if len(hits) > maxItems {
		hits = hits[:maxItems]
	}
	out := make([]db.AIGlossaryEntry, 0, len(hits))
	for _, h := range hits {
		out = append(out, h.entry)
	}
	return out
}

func formatGlossaryBlock(entries []db.AIGlossaryEntry) string {
	if len(entries) == 0 {
		return ""
	}
	var b strings.Builder
	b.WriteString("\n业务口径与 SQL 知识库参考：\n")
	for _, e := range entries {
		b.WriteString(fmt.Sprintf("- [%s] %s: %s", e.Category, e.Term, e.Definition))
		if e.SQLSnippet != "" {
			b.WriteString(fmt.Sprintf(" (示例SQL: %s)", e.SQLSnippet))
		}
		b.WriteByte('\n')
	}
	return b.String()
}

// ---------------- Inline SQL Rewrite (Cmd+K) ----------------

func (s *Server) handleAIInlineEdit(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	aiPolicy := s.loadAIPolicy(r.Context())
	if !aiPolicy.Enabled {
		writeError(w, http.StatusForbidden, "ai_disabled", "管理员已关闭全局 AI 助手功能")
		return
	}
	if aiPolicy.DailyQuotaPerUser > 0 && !canConfigureAI(p) {
		now := time.Now()
		sod := time.Date(now.Year(), now.Month(), now.Day(), 0, 0, 0, 0, now.Location()).UnixMilli()
		if used, err := s.store.CountUserAICallsSince(r.Context(), p.User.ID, sod); err == nil && used >= aiPolicy.DailyQuotaPerUser {
			writeError(w, http.StatusTooManyRequests, "ai_daily_quota_exceeded", "今日 AI 助手调用次数已达配额上限")
			return
		}
	}
	var req struct {
		AssetID       string `json:"assetId"`
		Database      string `json:"database"`
		Schema        string `json:"schema"`
		SelectedSQL   string `json:"selectedSql"`
		FullSQL       string `json:"fullSql"`
		Instruction   string `json:"instruction"`
		Action        string `json:"action"` // rewrite | comment | optimize | fix | convert
		TargetDialect string `json:"targetDialect"`
		ModelID       string `json:"modelId"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	srcSQL := firstString(strings.TrimSpace(req.SelectedSQL), strings.TrimSpace(req.FullSQL))
	if srcSQL == "" {
		writeError(w, http.StatusBadRequest, "missing_sql", "请先选中或输入 SQL 语句")
		return
	}
	action := firstString(strings.ToLower(strings.TrimSpace(req.Action)), "rewrite")
	var assetPtr *db.Asset
	dialect := "postgresql"
	if strings.TrimSpace(req.AssetID) != "" {
		if a, err := s.store.GetAssetByID(r.Context(), strings.TrimSpace(req.AssetID)); err == nil && a.ID != "" {
			assetPtr = &a
			dialect = firstString(a.DriverKey, dialect)
		}
	}
	start := time.Now()
	glossary := s.matchGlossaryForPrompt(r.Context(), req.AssetID, srcSQL+" "+req.Instruction, 4)
	ctxMeta := aiContextMeta{Dialect: dialect, RAGMatches: len(glossary)}

	sqlForLLM := srcSQL
	instrForLLM := req.Instruction
	if aiPolicy.MaskPIIInContext {
		var n int
		sqlForLLM, n = redactAIContextText(sqlForLLM)
		ctxMeta.RedactedCount += n
		instrForLLM, n = redactAIContextText(instrForLLM)
		ctxMeta.RedactedCount += n
	}

	// Deterministic C++ SQL conversion when action=convert without custom instruction.
	if action == "convert" && strings.TrimSpace(req.TargetDialect) != "" && s.worker != nil {
		if convRes, err := s.worker.ConvertSQL(r.Context(), worker.ConvertSQLParams{
			SourceDriver: dialect, TargetDriver: req.TargetDialect,
			Database: req.Database, Schema: req.Schema, SQL: srcSQL, TenantUserID: p.User.ID,
		}); err == nil && strings.TrimSpace(convRes.ConvertedSQL) != "" {
			prep := preparedAIChat{req: aiChatRequestBody{Mode: "inline_convert"}, asset: assetPtr, startedAt: start, ctxMeta: ctxMeta}
			s.recordAIChatAudit(r.Context(), p, prep, "", "quesail-cpp-converter", "builtin", "", convRes.ConvertedSQL)
			writeJSON(w, http.StatusOK, map[string]any{
				"rewrittenSql": convRes.ConvertedSQL,
				"explanation":  fmt.Sprintf("已通过 Quesail C++ 方言转换器将 %s 转换为 %s。", strings.ToUpper(dialect), strings.ToUpper(req.TargetDialect)),
				"provider":     "quesail-cpp-converter",
				"context":      ctxMeta,
			})
			return
		}
	}

	if prof, ok := s.resolveUsableAIModel(r.Context(), p, req.ModelID); ok && prof.BaseURL != "" {
		sysPrompt := fmt.Sprintf("你是 Quesail 内联 SQL 改写引擎。目标方言：%s。请先简要说明修改要点（不超过 2 行），再给出一个完整可执行的 ```sql 代码块。%s", dialect, formatGlossaryBlock(glossary))
		userPrompt := fmt.Sprintf("操作类型：%s\n目标方言：%s\n修改指令：%s\n\n待改写 SQL：\n```sql\n%s\n```",
			action, firstString(req.TargetDialect, dialect), firstString(instrForLLM, action), truncateStr(sqlForLLM, 4000))
		var apiKey string
		if prof.APIKeyEnc != "" {
			if dec, err := s.vault.Decrypt(prof.APIKeyEnc); err == nil {
				apiKey = string(dec)
			}
		}
		msgs := []map[string]string{{"role": "user", "content": userPrompt}}
		reply, err := callLLMProviderWithRetry(r.Context(), prof, apiKey, s.decryptModelCustomHeaders(prof), sysPrompt, msgs, prof.OutputTokens)
		if err == nil && strings.TrimSpace(reply) != "" {
			rewritten := firstString(extractSQLBlock(reply), srcSQL)
			prep := preparedAIChat{req: aiChatRequestBody{Mode: "inline_" + action}, asset: assetPtr, startedAt: start, sysPrompt: sysPrompt, messages: msgs, ctxMeta: ctxMeta}
			s.recordAIChatAudit(r.Context(), p, prep, prof.ID, firstString(prof.Name, prof.Model), "ok", "", reply)
			writeJSON(w, http.StatusOK, map[string]any{
				"rewrittenSql": rewritten,
				"explanation":  strings.TrimSpace(fencedSQLRe.ReplaceAllString(reply, "")),
				"provider":     firstString(prof.Name, prof.Model),
				"context":      ctxMeta,
			})
			return
		}
	}

	// Deterministic local fallback rewrite
	rewritten := srcSQL
	expl := "未配置外部模型，已使用内置规则生成改写建议。"
	switch action {
	case "comment":
		rewritten = fmt.Sprintf("-- 方言: %s | 作用: %s\n%s", strings.ToUpper(dialect), firstString(req.Instruction, "业务查询语句"), srcSQL)
		expl = "已添加头部中文业务说明注释。"
	case "optimize":
		up := strings.ToUpper(srcSQL)
		if isReadOnlySQLPrefix(srcSQL) && !strings.Contains(up, "LIMIT") && !strings.Contains(up, "FETCH FIRST") && !strings.Contains(up, "TOP ") {
			clause := aiSelectLimitClause(dialect, 100)
			if clause != "" {
				rewritten = strings.TrimRight(strings.TrimSpace(srcSQL), ";") + "\n" + clause + ";"
			}
		}
		expl = "已补充只读查询分页上限保护，避免大表结果集膨胀。"
	default:
		expl, rewritten = buildLocalCopilotReply("fix_error", dialect, req.Instruction, srcSQL, "", "", "")
		if strings.TrimSpace(rewritten) == "" {
			rewritten = srcSQL
		}
	}
	prep := preparedAIChat{req: aiChatRequestBody{Mode: "inline_" + action}, asset: assetPtr, startedAt: start, ctxMeta: ctxMeta}
	s.recordAIChatAudit(r.Context(), p, prep, "", "quesail-builtin-copilot", "builtin", "", rewritten)
	writeJSON(w, http.StatusOK, map[string]any{
		"rewrittenSql": rewritten,
		"explanation":  expl,
		"provider":     "quesail-builtin-copilot",
		"context":      ctxMeta,
	})
}

// ---------------- Ticket AI Pre-Check ----------------

func (s *Server) handleTicketAIPrecheck(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	tid := strings.TrimSpace(r.PathValue("ticketId"))
	tk, err := s.store.GetTicketByID(r.Context(), tid)
	if err != nil {
		writeError(w, http.StatusNotFound, "not_found", "工单不存在")
		return
	}
	if !p.IsSuperAdmin && tk.ApplicantID != p.User.ID && !p.HasCapability("ticket:approve") && !p.HasCapability("audit:read") {
		writeError(w, http.StatusForbidden, "forbidden", "无权预审该工单")
		return
	}
	var payload ticket.Payload
	_ = json.Unmarshal(tk.PayloadJSON, &payload)
	sqlText := strings.TrimSpace(payload.SQL)
	up := strings.ToUpper(sqlText)
	score := 15
	var lockRisks []string
	var checklist []string
	if strings.EqualFold(tk.EnvTier, "prod") {
		score += 25
		checklist = append(checklist, "确认已在测试/预发环境完成回归验证并保留变更前快照")
	}
	if strings.Contains(up, "DROP TABLE") || strings.Contains(up, "DROP DATABASE") || strings.Contains(up, "TRUNCATE ") {
		score += 45
		lockRisks = append(lockRisks, "包含破坏性 DDL（DROP/TRUNCATE），会获取排他元数据锁且不可逆")
	} else if strings.Contains(up, "ALTER TABLE") {
		score += 25
		lockRisks = append(lockRisks, "ALTER TABLE 可能触发 MDL 锁等待或大表重建，建议评估在线 DDL 窗口")
	}
	if (strings.Contains(up, "UPDATE ") || strings.Contains(up, "DELETE ")) && !strings.Contains(up, " WHERE ") {
		score += 40
		lockRisks = append(lockRisks, "检测到缺少 WHERE 条件的全表 UPDATE/DELETE，存在严重误改写风险")
	}
	if payload.Impact != nil && payload.Impact.TotalAffectedRows > 10000 {
		score += 15
		lockRisks = append(lockRisks, fmt.Sprintf("预估影响行数约 %d 行，建议分批执行并关注主从延迟", payload.Impact.TotalAffectedRows))
	}
	if score > 100 {
		score = 100
	}
	level := "low"
	advice := "风险可控，常规核对影响面后可批准执行。"
	if score >= 70 {
		level = "high"
		advice = "高风险变更：建议 DBA 复核执行窗口、备库延迟与可逆回滚方案后再审批。"
	} else if score >= 40 {
		level = "medium"
		advice = "中风险变更：建议确认锁表影响与回滚脚本可用性。"
	}
	rollbackNote := "尚未检测到自动生成的回滚 SQL，建议审批前补充逆向脚本或备份。"
	if strings.TrimSpace(tk.RollbackSQL) != "" {
		rollbackNote = "已附带回滚 SQL 草案，建议确认主键与字段映射完整。"
	}
	checklist = append(checklist, "核对目标库/Schema 与工单标题一致", "变更完成后执行关键业务只读校验 SQL")
	if len(lockRisks) == 0 {
		lockRisks = append(lockRisks, "未检测到明显的破坏性或无条件全表操作")
	}
	summary := fmt.Sprintf("AI 预审评估完成：风险分 %d/100（%s）。", score, strings.ToUpper(level))
	provider := "quesail-builtin-reviewer"
	start := time.Now()
	aiPolicy := s.loadAIPolicy(r.Context())
	if aiPolicy.Enabled {
		if prof, ok := s.resolveUsableAIModel(r.Context(), p, ""); ok && prof.BaseURL != "" {
			sqlSafe := sqlText
			if aiPolicy.MaskPIIInContext {
				sqlSafe, _ = redactAIContextText(sqlSafe)
			}
			var apiKey string
			if prof.APIKeyEnc != "" {
				if dec, err := s.vault.Decrypt(prof.APIKeyEnc); err == nil {
					apiKey = string(dec)
				}
			}
			sysP := "你是资深 DBA 变更评审官。请用简洁中文返回一段不超过 180 字的评审建议，涵盖锁表风险、回滚要点与审批意见。"
			userP := fmt.Sprintf("环境：%s\n类型：%s\n标题：%s\n基线风险分：%d\nSQL：\n%s",
				tk.EnvTier, tk.TicketKind, tk.Title, score, truncateStr(sqlSafe, 3000))
			if reply, err := callLLMProviderWithRetry(r.Context(), prof, apiKey, s.decryptModelCustomHeaders(prof), sysP, []map[string]string{{"role": "user", "content": userP}}, 256); err == nil && strings.TrimSpace(reply) != "" {
				advice = strings.TrimSpace(reply)
				provider = firstString(prof.Name, prof.Model)
			}
		}
	}
	prep := preparedAIChat{req: aiChatRequestBody{Mode: "ticket_precheck"}, startedAt: start}
	s.recordAIChatAudit(r.Context(), p, prep, "", provider, "ok", "", advice)
	writeJSON(w, http.StatusOK, map[string]any{
		"ticketId":           tk.ID,
		"score":              score,
		"riskLevel":          level,
		"summary":            summary,
		"lockRisks":          lockRisks,
		"rollbackAssessment": rollbackNote,
		"checklist":          checklist,
		"approvalAdvice":     advice,
		"provider":           provider,
		"elapsedMs":          time.Since(start).Milliseconds(),
	})
}
