package httpapi

import (
	"bufio"
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"regexp"
	"sort"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

var (
	aiRedactDSNRe      = regexp.MustCompile(`(?i)\b(mysql|postgres|postgresql|mongodb|redis|oracle|dm|http|https)://[^:\s/]+:[^@\s]+@`)
	aiRedactAssignRe   = regexp.MustCompile(`(?i)\b(password|passwd|pwd|secret|api_?key|access_?token|private_?key)\s*([:=])\s*(['"]?)([^\s'",;)}\]]+)(['"]?)`)
	aiRedactBearerRe   = regexp.MustCompile(`(?i)\bBearer\s+[A-Za-z0-9._\-]{8,}`)
	aiRedactKeyTokenRe = regexp.MustCompile(`\b(?:sk-[A-Za-z0-9_\-]{12,}|qs_mcp_[0-9a-fA-F]{12,})\b`)
	aiRedactMobileRe   = regexp.MustCompile(`\b1[3-9]\d{9}\b`)
	aiRedactIDCardRe   = regexp.MustCompile(`\b[1-9]\d{5}(?:19|20)\d{2}(?:0[1-9]|1[0-2])(?:0[1-9]|[12]\d|3[01])\d{3}[\dXx]\b`)
	aiRedactEmailRe    = regexp.MustCompile(`\b([A-Za-z0-9._%+\-]{1,64})@([A-Za-z0-9.\-]+\.[A-Za-z]{2,})\b`)
)

// redactAIContextText masks sensitive credentials and PII before outbound LLM calls.
func redactAIContextText(input string) (string, int) {
	if input == "" {
		return "", 0
	}
	count := 0
	out := aiRedactDSNRe.ReplaceAllStringFunc(input, func(m string) string {
		count++
		if idx := strings.Index(m, "://"); idx > 0 {
			return m[:idx+3] + "***:***@"
		}
		return "***:***@"
	})
	out = aiRedactAssignRe.ReplaceAllStringFunc(out, func(m string) string {
		sub := aiRedactAssignRe.FindStringSubmatch(m)
		if len(sub) < 6 || strings.Contains(sub[4], "REDACTED") || strings.Contains(sub[4], "***") {
			return m
		}
		count++
		return sub[1] + sub[2] + sub[3] + "***REDACTED***" + sub[5]
	})
	out = aiRedactBearerRe.ReplaceAllStringFunc(out, func(_ string) string {
		count++
		return "Bearer ***REDACTED***"
	})
	out = aiRedactKeyTokenRe.ReplaceAllStringFunc(out, func(_ string) string {
		count++
		return "***TOKEN***"
	})
	out = aiRedactIDCardRe.ReplaceAllStringFunc(out, func(m string) string {
		count++
		return m[:4] + "**********" + m[14:]
	})
	out = aiRedactMobileRe.ReplaceAllStringFunc(out, func(m string) string {
		count++
		return m[:3] + "****" + m[7:]
	})
	out = aiRedactEmailRe.ReplaceAllStringFunc(out, func(m string) string {
		sub := aiRedactEmailRe.FindStringSubmatch(m)
		if len(sub) < 3 {
			return m
		}
		count++
		local := sub[1]
		if len(local) <= 2 {
			local = local[:1] + "***"
		} else {
			local = local[:2] + "***"
		}
		return local + "@" + sub[2]
	})
	return out, count
}

func (s *Server) decryptModelCustomHeaders(m AIModelProfile) map[string]string {
	if strings.TrimSpace(m.CustomHeadersEnc) == "" {
		return nil
	}
	raw, err := s.vault.Decrypt(m.CustomHeadersEnc)
	if err != nil {
		return nil
	}
	var out map[string]string
	if json.Unmarshal(raw, &out) != nil || len(out) == 0 {
		return nil
	}
	return out
}

func sortedHeaderKeys(h map[string]string) []string {
	if len(h) == 0 {
		return []string{}
	}
	keys := make([]string, 0, len(h))
	for k, v := range h {
		k = strings.TrimSpace(k)
		if k != "" && strings.TrimSpace(v) != "" {
			keys = append(keys, k)
		}
	}
	sort.Strings(keys)
	return keys
}

func sanitizeCustomHeaders(in map[string]string) map[string]string {
	out := make(map[string]string)
	for k, v := range in {
		k = strings.TrimSpace(k)
		v = strings.TrimSpace(v)
		if k == "" || v == "" {
			continue
		}
		out[k] = v
	}
	return out
}

func applyLLMHeaders(req *http.Request, style, apiKey string, sendAPIKey bool, customHeaders map[string]string) {
	req.Header.Set("Content-Type", "application/json")
	if sendAPIKey && apiKey != "" {
		if style == "anthropic_messages" {
			req.Header.Set("x-api-key", apiKey)
			req.Header.Set("anthropic-version", "2023-06-01")
		} else {
			req.Header.Set("Authorization", "Bearer "+apiKey)
		}
	}
	for k, v := range customHeaders {
		k = strings.TrimSpace(k)
		if k == "" || strings.EqualFold(k, "Host") || strings.EqualFold(k, "Content-Length") {
			continue
		}
		req.Header.Set(k, v)
	}
}

type llmHTTPError struct {
	StatusCode int
	Body       string
}

func (e *llmHTTPError) Error() string {
	return fmt.Sprintf("HTTP %d: %s", e.StatusCode, truncateStr(e.Body, 280))
}

func isRetryableLLMError(ctx context.Context, err error) bool {
	if err == nil || ctx.Err() != nil {
		return false
	}
	var he *llmHTTPError
	if errors.As(err, &he) {
		return he.StatusCode == http.StatusTooManyRequests ||
			he.StatusCode == http.StatusRequestTimeout ||
			he.StatusCode >= 500
	}
	return true
}

func applyAIRuntimeOverrides(prof AIModelProfile, modelName, reasoningEffort string) AIModelProfile {
	if m := strings.TrimSpace(modelName); m != "" && len(m) <= 200 {
		prof.Model = m
	}
	if re := strings.TrimSpace(reasoningEffort); re != "" && len(re) <= 32 {
		prof.ReasoningEffort = re
	}
	return prof
}

func formatAIProviderLabel(prof AIModelProfile, hasModelOverride bool) string {
	base := firstString(prof.Name, prof.Model)
	if hasModelOverride && prof.Name != "" && prof.Model != "" && !strings.EqualFold(prof.Name, prof.Model) {
		return fmt.Sprintf("%s (%s)", prof.Name, prof.Model)
	}
	return base
}

func buildLLMPayload(style, modelName string, temperature float64, reasoningEffort string, sysPrompt string, messages []map[string]string, maxTokens int, stream bool) map[string]any {
	effort := strings.TrimSpace(reasoningEffort)
	var payloadMap map[string]any
	switch style {
	case "anthropic_messages":
		if maxTokens <= 0 {
			maxTokens = 1024
		}
		msgs := make([]map[string]string, 0, len(messages))
		for _, m := range messages {
			if m["role"] != "system" {
				msgs = append(msgs, m)
			}
		}
		payloadMap = map[string]any{"model": modelName, "max_tokens": maxTokens, "messages": msgs}
		if strings.TrimSpace(sysPrompt) != "" {
			payloadMap["system"] = sysPrompt
		}
		if temperature >= 0 && temperature <= 1.0 {
			payloadMap["temperature"] = temperature
		}
	case "openai_responses":
		inputItems := make([]map[string]any, 0, len(messages))
		for _, m := range messages {
			if m["role"] != "system" {
				inputItems = append(inputItems, map[string]any{"role": m["role"], "content": m["content"]})
			}
		}
		payloadMap = map[string]any{"model": modelName, "input": inputItems}
		if strings.TrimSpace(sysPrompt) != "" {
			payloadMap["instructions"] = sysPrompt
		}
		if effort != "" {
			payloadMap["reasoning"] = map[string]any{"effort": effort}
			if maxTokens > 0 && maxTokens < 8192 {
				maxTokens = 8192
			}
		}
		if maxTokens > 0 {
			payloadMap["max_output_tokens"] = maxTokens
		}
	default:
		allMsgs := make([]map[string]string, 0, len(messages)+1)
		if strings.TrimSpace(sysPrompt) != "" {
			allMsgs = append(allMsgs, map[string]string{"role": "system", "content": sysPrompt})
		}
		for _, m := range messages {
			if m["role"] != "system" {
				allMsgs = append(allMsgs, m)
			}
		}
		payloadMap = map[string]any{"model": modelName, "messages": allMsgs}
		if effort != "" {
			payloadMap["reasoning_effort"] = effort
			if maxTokens > 0 && maxTokens < 8192 {
				maxTokens = 8192
			}
		} else {
			payloadMap["temperature"] = temperature
		}
		if maxTokens > 0 {
			payloadMap["max_tokens"] = maxTokens
		}
	}
	if stream {
		payloadMap["stream"] = true
	}
	return payloadMap
}

func parseLLMResponseBody(style string, body []byte) (string, error) {
	switch style {
	case "anthropic_messages":
		var out struct {
			Content []struct {
				Type string `json:"type"`
				Text string `json:"text"`
			} `json:"content"`
		}
		if err := json.Unmarshal(body, &out); err != nil {
			return "", fmt.Errorf("解析 Anthropic 响应失败: %w", err)
		}
		var parts []string
		for _, blk := range out.Content {
			if blk.Text != "" {
				parts = append(parts, blk.Text)
			}
		}
		if len(parts) == 0 {
			return "", errors.New("Anthropic 返回内容为空")
		}
		return strings.Join(parts, "\n"), nil
	case "openai_responses":
		var out struct {
			OutputText string `json:"output_text"`
			Output     []struct {
				Content []struct {
					Text string `json:"text"`
				} `json:"content"`
			} `json:"output"`
		}
		if err := json.Unmarshal(body, &out); err != nil {
			return "", fmt.Errorf("解析 OpenAI Responses 响应失败: %w", err)
		}
		if strings.TrimSpace(out.OutputText) != "" {
			return out.OutputText, nil
		}
		var parts []string
		for _, item := range out.Output {
			for _, c := range item.Content {
				if c.Text != "" {
					parts = append(parts, c.Text)
				}
			}
		}
		if len(parts) == 0 {
			return "", errors.New("OpenAI Responses 返回内容为空")
		}
		return strings.Join(parts, "\n"), nil
	default:
		var out struct {
			Choices []struct {
				Message struct {
					Content string `json:"content"`
				} `json:"message"`
			} `json:"choices"`
		}
		if err := json.Unmarshal(body, &out); err != nil {
			return "", fmt.Errorf("解析 OpenAI 兼容响应失败: %w", err)
		}
		if len(out.Choices) == 0 {
			return "", errors.New("模型返回 choices 为空")
		}
		return out.Choices[0].Message.Content, nil
	}
}

func callLLMProvider(
	ctx context.Context,
	profile AIModelProfile,
	apiKey string,
	customHeaders map[string]string,
	sysPrompt string,
	messages []map[string]string,
	maxTokens int,
) (string, error) {
	style := firstString(profile.APIStyle, "chat_completions")
	endpoint := normalizeLLMRequestURL(profile.BaseURL, style)
	if endpoint == "" {
		return "", errors.New("未配置模型接口地址")
	}
	if maxTokens <= 0 && profile.OutputTokens > 0 {
		maxTokens = profile.OutputTokens
	}
	modelName := firstString(strings.TrimSpace(profile.Model), "gpt-4o-mini")
	payload, err := json.Marshal(buildLLMPayload(style, modelName, profile.Temperature, profile.ReasoningEffort, sysPrompt, messages, maxTokens, false))
	if err != nil {
		return "", err
	}
	req, err := http.NewRequestWithContext(ctx, http.MethodPost, endpoint, bytes.NewReader(payload))
	if err != nil {
		return "", err
	}
	applyLLMHeaders(req, style, apiKey, profile.SendAPIKey, customHeaders)
	cli := buildLLMHTTPClient(profile.ProxyURL, 35*time.Second)
	resp, err := cli.Do(req)
	if err != nil {
		return "", err
	}
	defer resp.Body.Close()
	body, _ := io.ReadAll(io.LimitReader(resp.Body, 512*1024))
	if resp.StatusCode < 200 || resp.StatusCode >= 300 {
		return "", &llmHTTPError{StatusCode: resp.StatusCode, Body: string(body)}
	}
	return parseLLMResponseBody(style, body)
}

func callLLMProviderWithRetry(
	ctx context.Context,
	profile AIModelProfile,
	apiKey string,
	customHeaders map[string]string,
	sysPrompt string,
	messages []map[string]string,
	maxTokens int,
) (string, error) {
	retries := profile.MaxRetries
	if retries < 0 {
		retries = 0
	}
	if retries > 3 {
		retries = 3
	}
	var lastErr error
	for attempt := 0; attempt <= retries; attempt++ {
		if attempt > 0 {
			backoff := time.Duration(200*(1<<(attempt-1))) * time.Millisecond
			timer := time.NewTimer(backoff)
			select {
			case <-ctx.Done():
				timer.Stop()
				return "", ctx.Err()
			case <-timer.C:
			}
		}
		reply, err := callLLMProvider(ctx, profile, apiKey, customHeaders, sysPrompt, messages, maxTokens)
		if err == nil {
			return reply, nil
		}
		lastErr = err
		if !isRetryableLLMError(ctx, err) {
			break
		}
	}
	return "", lastErr
}

func (s *Server) resolveFallbackAIModel(ctx context.Context, p *rbac.Principal, primaryID string, pol AIAssistantPolicy) (AIModelProfile, bool) {
	fid := strings.TrimSpace(pol.FallbackModelID)
	if fid == "" || fid == primaryID {
		return AIModelProfile{}, false
	}
	for _, m := range s.loadAIModelProfiles(ctx) {
		if m.ID == fid && m.Enabled && principalCanUseAIModel(p, m) && strings.TrimSpace(m.BaseURL) != "" {
			return m, true
		}
	}
	return AIModelProfile{}, false
}

func extractSSEDelta(style string, data []byte) string {
	switch style {
	case "anthropic_messages":
		var ev struct {
			Type  string `json:"type"`
			Delta struct {
				Text string `json:"text"`
			} `json:"delta"`
		}
		if json.Unmarshal(data, &ev) == nil && ev.Type == "content_block_delta" {
			return ev.Delta.Text
		}
	case "openai_responses":
		var ev struct {
			Type  string `json:"type"`
			Delta string `json:"delta"`
		}
		if json.Unmarshal(data, &ev) == nil && ev.Type == "response.output_text.delta" {
			return ev.Delta
		}
	default:
		var ev struct {
			Choices []struct {
				Delta struct {
					Content string `json:"content"`
				} `json:"delta"`
			} `json:"choices"`
		}
		if json.Unmarshal(data, &ev) == nil && len(ev.Choices) > 0 {
			return ev.Choices[0].Delta.Content
		}
	}
	return ""
}

func streamLLMProvider(
	ctx context.Context,
	profile AIModelProfile,
	apiKey string,
	customHeaders map[string]string,
	sysPrompt string,
	messages []map[string]string,
	maxTokens int,
	onDelta func(string),
) (string, error) {
	style := firstString(profile.APIStyle, "chat_completions")
	endpoint := normalizeLLMRequestURL(profile.BaseURL, style)
	if endpoint == "" {
		return "", errors.New("未配置模型接口地址")
	}
	if maxTokens <= 0 && profile.OutputTokens > 0 {
		maxTokens = profile.OutputTokens
	}
	modelName := firstString(strings.TrimSpace(profile.Model), "gpt-4o-mini")
	payload, err := json.Marshal(buildLLMPayload(style, modelName, profile.Temperature, profile.ReasoningEffort, sysPrompt, messages, maxTokens, true))
	if err != nil {
		return "", err
	}
	req, err := http.NewRequestWithContext(ctx, http.MethodPost, endpoint, bytes.NewReader(payload))
	if err != nil {
		return "", err
	}
	applyLLMHeaders(req, style, apiKey, profile.SendAPIKey, customHeaders)
	req.Header.Set("Accept", "text/event-stream")
	cli := buildLLMHTTPClient(profile.ProxyURL, 90*time.Second)
	resp, err := cli.Do(req)
	if err != nil {
		return "", err
	}
	defer resp.Body.Close()
	if resp.StatusCode < 200 || resp.StatusCode >= 300 {
		body, _ := io.ReadAll(io.LimitReader(resp.Body, 512*1024))
		return "", &llmHTTPError{StatusCode: resp.StatusCode, Body: string(body)}
	}
	ct := strings.ToLower(resp.Header.Get("Content-Type"))
	if strings.Contains(ct, "application/json") && !strings.Contains(ct, "text/event-stream") {
		body, _ := io.ReadAll(io.LimitReader(resp.Body, 512*1024))
		text, pErr := parseLLMResponseBody(style, body)
		if pErr != nil {
			return "", pErr
		}
		if onDelta != nil && text != "" {
			onDelta(text)
		}
		return text, nil
	}

	var acc strings.Builder
	scanner := bufio.NewScanner(resp.Body)
	scanner.Buffer(make([]byte, 0, 64*1024), 1024*1024)
	for scanner.Scan() {
		line := strings.TrimSpace(scanner.Text())
		if !strings.HasPrefix(line, "data:") {
			continue
		}
		dataStr := strings.TrimSpace(strings.TrimPrefix(line, "data:"))
		if dataStr == "" || dataStr == "[DONE]" {
			continue
		}
		delta := extractSSEDelta(style, []byte(dataStr))
		if delta != "" {
			acc.WriteString(delta)
			if onDelta != nil {
				onDelta(delta)
			}
		}
	}
	if err := scanner.Err(); err != nil && acc.Len() == 0 {
		return "", err
	}
	if acc.Len() == 0 {
		return "", errors.New("流式响应内容为空")
	}
	return acc.String(), nil
}

type aiChatRequestBody struct {
	AssetID          string       `json:"assetId"`
	Database         string       `json:"database"`
	Schema           string       `json:"schema"`
	Mode             string       `json:"mode"`
	Prompt           string       `json:"prompt"`
	CurrentSQL       string       `json:"currentSql"`
	ErrorText        string       `json:"errorText"`
	SchemaSummary    string       `json:"schemaSummary"`
	ExplainPlan      string       `json:"explainPlan"`
	ModelID          string       `json:"modelId"`
	ModelName        string       `json:"modelName,omitempty"`
	ReasoningEffort  string       `json:"reasoningEffort,omitempty"`
	History          []aiChatTurn `json:"history"`
	AutoFetchContext *bool        `json:"autoFetchContext"`
}

type preparedAIChat struct {
	req             aiChatRequestBody
	asset           *db.Asset
	startedAt       time.Time
	policy          AIAssistantPolicy
	ctxMeta         aiContextMeta
	enrichedSummary string
	enrichedExplain string
	sysPrompt       string
	messages        []map[string]string
}

func (s *Server) prepareAIChatExecution(r *http.Request, p *rbac.Principal) (preparedAIChat, int, string, string) {
	aiPolicy := s.loadAIPolicy(r.Context())
	if !aiPolicy.Enabled {
		return preparedAIChat{}, http.StatusForbidden, "ai_disabled", "管理员已关闭全局 AI 助手功能"
	}
	if aiPolicy.DailyQuotaPerUser > 0 && !canConfigureAI(p) {
		now := time.Now()
		startOfDay := time.Date(now.Year(), now.Month(), now.Day(), 0, 0, 0, 0, now.Location()).UnixMilli()
		if used, err := s.store.CountUserAICallsSince(r.Context(), p.User.ID, startOfDay); err == nil && used >= aiPolicy.DailyQuotaPerUser {
			return preparedAIChat{}, http.StatusTooManyRequests, "ai_daily_quota_exceeded", "今日 AI 助手调用次数已达管理员设置的配额上限"
		}
	}
	var req aiChatRequestBody
	if err := decodeJSON(r, &req); err != nil {
		return preparedAIChat{}, http.StatusBadRequest, "bad_request", err.Error()
	}

	var assetPtr *db.Asset
	if strings.TrimSpace(req.AssetID) != "" {
		if asset, err := s.store.GetAssetByID(r.Context(), strings.TrimSpace(req.AssetID)); err == nil && asset.ID != "" {
			assetPtr = &asset
		}
	}
	autoFetch := true
	if req.AutoFetchContext != nil {
		autoFetch = *req.AutoFetchContext
	}
	if !aiPolicy.AllowSchemaAutoEnrich {
		autoFetch = false
	}
	if assetPtr != nil {
		if !aiEnvTierAllowed(aiPolicy, assetPtr.EnvTier) {
			autoFetch = false
		}
		mcpPol := s.loadMCPPolicy(r.Context())
		if cp, ok := mcpPol.ConnectionPolicies[assetPtr.ID]; ok && cp.AllowAIContext != nil && !*cp.AllowAIContext {
			autoFetch = false
		}
	}
	explainInput := req.ExplainPlan
	if !aiPolicy.AllowExplainAutoEnrich {
		explainInput = ""
	}
	enrichedSummary, enrichedExplain, ctxMeta := s.enrichAIContext(
		r.Context(), p, assetPtr, req.Database, req.Schema, req.Mode, req.CurrentSQL, req.Prompt, req.SchemaSummary, explainInput, autoFetch,
	)
	if !aiPolicy.AllowExplainAutoEnrich {
		enrichedExplain = ""
		ctxMeta.HasExplain = false
	}

	promptText := req.Prompt
	sqlText := req.CurrentSQL
	errText := req.ErrorText
	summaryForLLM := enrichedSummary
	explainForLLM := enrichedExplain
	if aiPolicy.MaskPIIInContext {
		var n int
		promptText, n = redactAIContextText(promptText)
		ctxMeta.RedactedCount += n
		sqlText, n = redactAIContextText(sqlText)
		ctxMeta.RedactedCount += n
		errText, n = redactAIContextText(errText)
		ctxMeta.RedactedCount += n
		summaryForLLM, n = redactAIContextText(summaryForLLM)
		ctxMeta.RedactedCount += n
		explainForLLM, n = redactAIContextText(explainForLLM)
		ctxMeta.RedactedCount += n
	}

	sysPrompt := fmt.Sprintf("你是 Quesail 数据库平台的资深 DBA 与 SQL 助手。当前目标方言：%s，数据库：%s，Schema：%s。请用简洁中文回答；如果给出了可执行 SQL 或 DDL，请放在 ```sql 代码块中。\n已知表结构摘要：\n%s\n%s",
		ctxMeta.Dialect,
		firstString(req.Database, "-"),
		firstString(req.Schema, "-"),
		truncateStr(summaryForLLM, 3500),
		func() string {
			if explainForLLM == "" {
				return ""
			}
			return "\n当前 SQL 执行计划 (EXPLAIN)：\n" + truncateStr(explainForLLM, 2500)
		}(),
	)
	if strings.TrimSpace(aiPolicy.GlobalSystemPrompt) != "" {
		sysPrompt = strings.TrimSpace(aiPolicy.GlobalSystemPrompt) + "\n\n" + sysPrompt
	}
	assetIDForRAG := ""
	if assetPtr != nil {
		assetIDForRAG = assetPtr.ID
	}
	if matched := s.matchGlossaryForPrompt(r.Context(), assetIDForRAG, req.Prompt+" "+req.CurrentSQL, 5); len(matched) > 0 {
		ctxMeta.RAGMatches = len(matched)
		sysPrompt += formatGlossaryBlock(matched)
	}

	messages := make([]map[string]string, 0, 8)
	hist := req.History
	if len(hist) > 6 {
		hist = hist[len(hist)-6:]
	}
	for _, turn := range hist {
		role := strings.ToLower(strings.TrimSpace(turn.Role))
		content := strings.TrimSpace(turn.Content)
		if (role == "user" || role == "assistant") && content != "" {
			if aiPolicy.MaskPIIInContext {
				var n int
				content, n = redactAIContextText(content)
				ctxMeta.RedactedCount += n
			}
			messages = append(messages, map[string]string{"role": role, "content": truncateStr(content, 1500)})
		}
	}
	userPrompt := fmt.Sprintf("模式：%s\n用户需求：%s\n\n当前 SQL：\n%s\n\n报错信息：\n%s",
		firstString(req.Mode, "chat"), promptText, truncateStr(sqlText, 3000), truncateStr(errText, 1200))
	messages = append(messages, map[string]string{"role": "user", "content": userPrompt})

	return preparedAIChat{
		req:             req,
		asset:           assetPtr,
		startedAt:       time.Now(),
		policy:          aiPolicy,
		ctxMeta:         ctxMeta,
		enrichedSummary: enrichedSummary,
		enrichedExplain: enrichedExplain,
		sysPrompt:       sysPrompt,
		messages:        messages,
	}, 0, "", ""
}

func writeSSEEvent(w http.ResponseWriter, flusher http.Flusher, event string, data any) {
	b, _ := json.Marshal(data)
	_, _ = fmt.Fprintf(w, "event: %s\ndata: %s\n\n", event, string(b))
	if flusher != nil {
		flusher.Flush()
	}
}

func (s *Server) handleAIChatStream(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	prep, errStatus, errCode, errMsg := s.prepareAIChatExecution(r, p)
	if errStatus != 0 {
		writeError(w, errStatus, errCode, errMsg)
		return
	}

	w.Header().Set("Content-Type", "text/event-stream; charset=utf-8")
	w.Header().Set("Cache-Control", "no-cache")
	w.Header().Set("Connection", "keep-alive")
	w.Header().Set("X-Accel-Buffering", "no")
	flusher, _ := w.(http.Flusher)

	hasModelOverride := strings.TrimSpace(prep.req.ModelName) != ""
	candidates := make([]AIModelProfile, 0, 2)
	if primary, ok := s.resolveUsableAIModel(r.Context(), p, prep.req.ModelID); ok && primary.BaseURL != "" {
		primary = applyAIRuntimeOverrides(primary, prep.req.ModelName, prep.req.ReasoningEffort)
		candidates = append(candidates, primary)
		if fb, ok := s.resolveFallbackAIModel(r.Context(), p, primary.ID, prep.policy); ok {
			candidates = append(candidates, fb)
		}
	}

	fallbackReason := ""
	primaryName := ""
	for idx, prof := range candidates {
		label := formatAIProviderLabel(prof, hasModelOverride && idx == 0)
		if idx == 0 {
			primaryName = label
		}
		var apiKey string
		if prof.APIKeyEnc != "" {
			if rawKey, err := s.vault.Decrypt(prof.APIKeyEnc); err == nil {
				apiKey = string(rawKey)
			}
		}
		customHeaders := s.decryptModelCustomHeaders(prof)
		emitted := false
		retries := prof.MaxRetries
		if retries > 2 {
			retries = 2
		}
		var fullText string
		var streamErr error
		for attempt := 0; attempt <= retries; attempt++ {
			if attempt > 0 {
				t := time.NewTimer(time.Duration(200*(1<<(attempt-1))) * time.Millisecond)
				select {
				case <-r.Context().Done():
					t.Stop()
					return
				case <-t.C:
				}
			}
			fullText, streamErr = streamLLMProvider(r.Context(), prof, apiKey, customHeaders, prep.sysPrompt, prep.messages, prof.OutputTokens, func(delta string) {
				if !emitted {
					emitted = true
					meta := map[string]any{
						"provider": label,
						"modelId":  prof.ID,
						"context":  prep.ctxMeta,
					}
					if idx > 0 && primaryName != "" {
						meta["fallbackFrom"] = primaryName
					}
					writeSSEEvent(w, flusher, "meta", meta)
				}
				writeSSEEvent(w, flusher, "delta", map[string]any{"text": delta})
			})
			if streamErr == nil || emitted || !isRetryableLLMError(r.Context(), streamErr) {
				break
			}
		}
		if streamErr == nil && strings.TrimSpace(fullText) != "" {
			fbFrom := ""
			status := "ok"
			done := map[string]any{
				"reply":        fullText,
				"suggestedSql": extractSQLBlock(fullText),
				"provider":     label,
				"modelId":      prof.ID,
				"context":      prep.ctxMeta,
			}
			if idx > 0 && primaryName != "" {
				fbFrom = primaryName
				status = "fallback"
				done["fallbackFrom"] = primaryName
			}
			s.recordAIChatAudit(r.Context(), p, prep, prof.ID, label, status, fbFrom, fullText)
			writeSSEEvent(w, flusher, "done", done)
			return
		}
		if emitted {
			s.recordAIChatAudit(r.Context(), p, prep, prof.ID, label, "ok", "", fullText)
			writeSSEEvent(w, flusher, "done", map[string]any{
				"reply":        fullText,
				"suggestedSql": extractSQLBlock(fullText),
				"provider":     label,
				"modelId":      prof.ID,
				"context":      prep.ctxMeta,
			})
			return
		}
		if streamErr != nil {
			fallbackReason = streamErr.Error()
		}
	}

	reply, suggestedSQL := buildLocalCopilotReply(prep.req.Mode, prep.ctxMeta.Dialect, prep.req.Prompt, prep.req.CurrentSQL, prep.req.ErrorText, prep.enrichedSummary, prep.enrichedExplain)
	s.recordAIChatAudit(r.Context(), p, prep, "", "quesail-builtin-copilot", "builtin", primaryName, reply)
	meta := map[string]any{"provider": "quesail-builtin-copilot", "context": prep.ctxMeta}
	if fallbackReason != "" {
		meta["fallbackReason"] = fallbackReason
	}
	writeSSEEvent(w, flusher, "meta", meta)
	writeSSEEvent(w, flusher, "delta", map[string]any{"text": reply})
	done := map[string]any{
		"reply":        reply,
		"suggestedSql": suggestedSQL,
		"provider":     "quesail-builtin-copilot",
		"context":      prep.ctxMeta,
	}
	if fallbackReason != "" {
		done["fallbackReason"] = fallbackReason
	}
	writeSSEEvent(w, flusher, "done", done)
}
