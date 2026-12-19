package httpapi

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

const (
	aiModelProfilesSettingKey = "ai_model_profiles_v2"
	aiPolicySettingKey        = "ai_assistant_policy_v2"
)

type AIModelProfile struct {
	ID             string   `json:"id"`
	Name           string   `json:"name"`
	ProviderPreset string   `json:"providerPreset"`
	APIStyle       string   `json:"apiStyle"` // chat_completions | openai_responses | anthropic_messages
	BaseURL        string   `json:"baseUrl"`
	Model          string   `json:"model"`
	APIKeyEnc      string   `json:"apiKeyEnc,omitempty"`
	SendAPIKey     bool     `json:"sendApiKey"`
	Temperature    float64  `json:"temperature"`
	ContextTokens  int      `json:"contextTokens"`
	OutputTokens   int      `json:"outputTokens"`
	MaxRetries     int      `json:"maxRetries"`
	ProxyURL       string   `json:"proxyUrl,omitempty"`
	IsDefault      bool     `json:"isDefault"`
	Enabled        bool     `json:"enabled"`
	AllowedRoles   []string `json:"allowedRoles"`
	Description    string   `json:"description,omitempty"`
	CreatedBy      string   `json:"createdBy,omitempty"`
	UpdatedMs      int64    `json:"updatedMs"`
}

type AIAssistantPolicy struct {
	Enabled                bool     `json:"enabled"`
	GlobalSystemPrompt     string   `json:"globalSystemPrompt"`
	AllowSchemaAutoEnrich  bool     `json:"allowSchemaAutoEnrich"`
	AllowExplainAutoEnrich bool     `json:"allowExplainAutoEnrich"`
	MaskPIIInContext       bool     `json:"maskPiiInContext"`
	AllowedEnvTiers        []string `json:"allowedEnvTiers"`
}

type aiProviderPresetSpec struct {
	ID       string `json:"id"`
	Title    string `json:"title"`
	APIStyle string `json:"apiStyle"`
	BaseURL  string `json:"baseUrl"`
	NeedsKey bool   `json:"needsKey"`
	Hint     string `json:"hint,omitempty"`
}

var aiProviderPresets = []aiProviderPresetSpec{
	{ID: "openai", Title: "OpenAI", APIStyle: "openai_responses", BaseURL: "https://api.openai.com/v1/responses", NeedsKey: true},
	{ID: "anthropic", Title: "Anthropic (Claude)", APIStyle: "anthropic_messages", BaseURL: "https://api.anthropic.com/v1/messages", NeedsKey: true},
	{ID: "gemini", Title: "Gemini (OpenAI 兼容)", APIStyle: "chat_completions", BaseURL: "https://generativelanguage.googleapis.com/v1beta/openai/chat/completions", NeedsKey: true},
	{ID: "deepseek", Title: "DeepSeek", APIStyle: "chat_completions", BaseURL: "https://api.deepseek.com/chat/completions", NeedsKey: true},
	{ID: "kimi", Title: "Kimi (Moonshot)", APIStyle: "chat_completions", BaseURL: "https://api.moonshot.ai/v1/chat/completions", NeedsKey: true},
	{ID: "qwen", Title: "Qwen (DashScope)", APIStyle: "chat_completions", BaseURL: "https://dashscope.aliyuncs.com/compatible-mode/v1/chat/completions", NeedsKey: true},
	{ID: "zhipu", Title: "智谱 (GLM)", APIStyle: "chat_completions", BaseURL: "https://open.bigmodel.cn/api/paas/v4/chat/completions", NeedsKey: true},
	{ID: "minimax", Title: "MiniMax", APIStyle: "chat_completions", BaseURL: "https://api.minimax.io/v1/chat/completions", NeedsKey: true},
	{ID: "ollama", Title: "Ollama (本机/内网)", APIStyle: "chat_completions", BaseURL: "http://host.docker.internal:11434/v1/chat/completions", NeedsKey: false, Hint: "Docker 容器内访问宿主机 Ollama 请使用 host.docker.internal"},
	{ID: "openai-compatible", Title: "OpenAI 兼容接口", APIStyle: "chat_completions", BaseURL: "", NeedsKey: true},
	{ID: "anthropic-compatible", Title: "Anthropic 兼容接口", APIStyle: "anthropic_messages", BaseURL: "", NeedsKey: true},
	{ID: "custom", Title: "自定义接口", APIStyle: "chat_completions", BaseURL: "", NeedsKey: true},
}

func defaultAIPolicy() AIAssistantPolicy {
	return AIAssistantPolicy{
		Enabled:                true,
		GlobalSystemPrompt:     "",
		AllowSchemaAutoEnrich:  true,
		AllowExplainAutoEnrich: true,
		MaskPIIInContext:       true,
		AllowedEnvTiers:        []string{"dev", "test", "staging", "prod"},
	}
}

func (s *Server) loadAIPolicy(ctx context.Context) AIAssistantPolicy {
	pol := defaultAIPolicy()
	raw, err := s.store.GetSetting(ctx, aiPolicySettingKey)
	if err == nil && strings.TrimSpace(raw) != "" {
		var parsed AIAssistantPolicy
		if json.Unmarshal([]byte(raw), &parsed) == nil {
			if parsed.AllowedEnvTiers == nil {
				parsed.AllowedEnvTiers = defaultAIPolicy().AllowedEnvTiers
			}
			pol = parsed
		}
	}
	return pol
}

func (s *Server) saveAIPolicy(ctx context.Context, pol AIAssistantPolicy) error {
	if pol.AllowedEnvTiers == nil {
		pol.AllowedEnvTiers = []string{}
	}
	b, _ := json.Marshal(pol)
	return s.store.SetSetting(ctx, aiPolicySettingKey, string(b))
}

func (s *Server) loadAIModelProfiles(ctx context.Context) []AIModelProfile {
	raw, err := s.store.GetSetting(ctx, aiModelProfilesSettingKey)
	if err == nil && strings.TrimSpace(raw) != "" {
		var list []AIModelProfile
		if json.Unmarshal([]byte(raw), &list) == nil && len(list) > 0 {
			for i := range list {
				if list[i].AllowedRoles == nil {
					list[i].AllowedRoles = []string{}
				}
				if list[i].APIStyle == "" {
					list[i].APIStyle = "chat_completions"
				}
			}
			return list
		}
		if json.Unmarshal([]byte(raw), &list) == nil {
			return list
		}
	}
	// Seed once from legacy single-profile ai_assistant_config if present.
	legacy := s.loadAIConfig(ctx)
	if strings.TrimSpace(legacy.BaseURL) != "" {
		seeded := AIModelProfile{
			ID:             "legacy-default",
			Name:           firstString(legacy.Model, "默认模型"),
			ProviderPreset: "openai-compatible",
			APIStyle:       "chat_completions",
			BaseURL:        legacy.BaseURL,
			Model:          firstString(legacy.Model, "gpt-4o-mini"),
			APIKeyEnc:      legacy.APIKeyEnc,
			SendAPIKey:     true,
			Temperature:    legacy.Temperature,
			MaxRetries:     2,
			IsDefault:      true,
			Enabled:        true,
			AllowedRoles:   []string{},
			UpdatedMs:      time.Now().UnixMilli(),
		}
		return []AIModelProfile{seeded}
	}
	return []AIModelProfile{}
}

func (s *Server) saveAIModelProfiles(ctx context.Context, list []AIModelProfile) error {
	b, _ := json.Marshal(list)
	if err := s.store.SetSetting(ctx, aiModelProfilesSettingKey, string(b)); err != nil {
		return err
	}
	// Keep legacy ai_assistant_config synced with the active default profile.
	var def *AIModelProfile
	for i := range list {
		if list[i].Enabled && list[i].IsDefault {
			def = &list[i]
			break
		}
	}
	if def == nil {
		for i := range list {
			if list[i].Enabled {
				def = &list[i]
				break
			}
		}
	}
	legacy := storedAIConfig{Provider: "openai-compatible", Model: "gpt-4o-mini", Temperature: 0.2}
	if def != nil {
		legacy.Provider = firstString(def.ProviderPreset, def.APIStyle)
		legacy.BaseURL = def.BaseURL
		legacy.Model = def.Model
		legacy.APIKeyEnc = def.APIKeyEnc
		legacy.Temperature = def.Temperature
	}
	lb, _ := json.Marshal(legacy)
	_ = s.store.SetSetting(ctx, aiConfigSettingKey, string(lb))
	return nil
}

func principalCanUseAIModel(p *rbac.Principal, m AIModelProfile) bool {
	if p == nil {
		return false
	}
	if canConfigureAI(p) || len(m.AllowedRoles) == 0 {
		return true
	}
	roleSet := map[string]bool{}
	for _, r := range p.Roles {
		roleSet[strings.ToLower(r.RoleCode)] = true
		roleSet[strings.ToLower(r.ID)] = true
	}
	for _, allowed := range m.AllowedRoles {
		low := strings.ToLower(strings.TrimSpace(allowed))
		if low != "" && roleSet[low] {
			return true
		}
	}
	return false
}

func aiModelView(m AIModelProfile, isAdmin bool) map[string]any {
	baseURL := ""
	proxyURL := ""
	if isAdmin {
		baseURL = m.BaseURL
		proxyURL = m.ProxyURL
	}
	allowedRoles := m.AllowedRoles
	if allowedRoles == nil {
		allowedRoles = []string{}
	}
	return map[string]any{
		"id":             m.ID,
		"name":           m.Name,
		"providerPreset": m.ProviderPreset,
		"apiStyle":       m.APIStyle,
		"baseUrl":        baseURL,
		"model":          m.Model,
		"hasApiKey":      m.APIKeyEnc != "",
		"sendApiKey":     m.SendAPIKey,
		"temperature":    m.Temperature,
		"contextTokens":  m.ContextTokens,
		"outputTokens":   m.OutputTokens,
		"maxRetries":     m.MaxRetries,
		"proxyUrl":       proxyURL,
		"isDefault":      m.IsDefault,
		"enabled":        m.Enabled,
		"allowedRoles":   allowedRoles,
		"description":    m.Description,
		"createdBy":      m.CreatedBy,
		"updatedMs":      m.UpdatedMs,
	}
}

func aiEnvTierAllowed(pol AIAssistantPolicy, envTier string) bool {
	if strings.TrimSpace(envTier) == "" || len(pol.AllowedEnvTiers) == 0 {
		return true
	}
	target := strings.ToLower(strings.TrimSpace(envTier))
	for _, tier := range pol.AllowedEnvTiers {
		if strings.ToLower(strings.TrimSpace(tier)) == target {
			return true
		}
	}
	return false
}

func (s *Server) resolveUsableAIModel(ctx context.Context, p *rbac.Principal, modelID string) (AIModelProfile, bool) {
	list := s.loadAIModelProfiles(ctx)
	if modelID = strings.TrimSpace(modelID); modelID != "" {
		for _, m := range list {
			if m.ID == modelID && m.Enabled && principalCanUseAIModel(p, m) {
				return m, true
			}
		}
	}
	for _, m := range list {
		if m.Enabled && m.IsDefault && principalCanUseAIModel(p, m) {
			return m, true
		}
	}
	for _, m := range list {
		if m.Enabled && principalCanUseAIModel(p, m) {
			return m, true
		}
	}
	return AIModelProfile{}, false
}

func normalizeLLMRequestURL(rawBaseURL, apiStyle string) string {
	u := strings.TrimRight(strings.TrimSpace(rawBaseURL), "/")
	if u == "" {
		return ""
	}
	low := strings.ToLower(u)
	switch apiStyle {
	case "openai_responses":
		if strings.HasSuffix(low, "/responses") {
			return u
		}
		if strings.HasSuffix(low, "/chat/completions") {
			return u[:len(u)-len("/chat/completions")] + "/responses"
		}
		if strings.HasSuffix(low, "/v1") {
			return u + "/responses"
		}
		return u + "/v1/responses"
	case "anthropic_messages":
		if strings.HasSuffix(low, "/messages") {
			return u
		}
		if strings.HasSuffix(low, "/v1") {
			return u + "/messages"
		}
		return u + "/v1/messages"
	default:
		if strings.HasSuffix(low, "/chat/completions") {
			return u
		}
		if strings.HasSuffix(low, "/responses") {
			return u[:len(u)-len("/responses")] + "/chat/completions"
		}
		return u + "/chat/completions"
	}
}

func normalizeLLMModelsListURL(rawBaseURL string) string {
	u := strings.TrimRight(strings.TrimSpace(rawBaseURL), "/")
	if u == "" {
		return ""
	}
	for _, suf := range []string{"/chat/completions", "/responses", "/messages", "/completions"} {
		if strings.HasSuffix(strings.ToLower(u), suf) {
			u = strings.TrimRight(u[:len(u)-len(suf)], "/")
			break
		}
	}
	if strings.HasSuffix(strings.ToLower(u), "/models") {
		return u
	}
	return u + "/models"
}

func buildLLMHTTPClient(proxyURL string, timeout time.Duration) *http.Client {
	cli := &http.Client{Timeout: timeout}
	if p := strings.TrimSpace(proxyURL); p != "" {
		if parsed, err := url.Parse(p); err == nil && (parsed.Scheme == "http" || parsed.Scheme == "https") {
			cli.Transport = &http.Transport{Proxy: http.ProxyURL(parsed)}
		}
	}
	return cli
}

func callLLMProvider(
	ctx context.Context,
	profile AIModelProfile,
	apiKey string,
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
	cli := buildLLMHTTPClient(profile.ProxyURL, 35*time.Second)

	var payloadMap map[string]any
	switch style {
	case "anthropic_messages":
		if maxTokens <= 0 {
			maxTokens = 1024
		}
		msgs := make([]map[string]string, 0, len(messages))
		for _, m := range messages {
			if m["role"] == "system" {
				continue
			}
			msgs = append(msgs, m)
		}
		payloadMap = map[string]any{
			"model":      modelName,
			"max_tokens": maxTokens,
			"messages":   msgs,
		}
		if strings.TrimSpace(sysPrompt) != "" {
			payloadMap["system"] = sysPrompt
		}
		if profile.Temperature >= 0 && profile.Temperature <= 1.0 {
			payloadMap["temperature"] = profile.Temperature
		}
	case "openai_responses":
		inputItems := make([]map[string]any, 0, len(messages))
		for _, m := range messages {
			if m["role"] == "system" {
				continue
			}
			inputItems = append(inputItems, map[string]any{
				"role":    m["role"],
				"content": m["content"],
			})
		}
		payloadMap = map[string]any{
			"model": modelName,
			"input": inputItems,
		}
		if strings.TrimSpace(sysPrompt) != "" {
			payloadMap["instructions"] = sysPrompt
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
			if m["role"] == "system" {
				continue
			}
			allMsgs = append(allMsgs, m)
		}
		payloadMap = map[string]any{
			"model":       modelName,
			"messages":    allMsgs,
			"temperature": profile.Temperature,
		}
		if maxTokens > 0 {
			payloadMap["max_tokens"] = maxTokens
		}
	}

	payload, err := json.Marshal(payloadMap)
	if err != nil {
		return "", err
	}
	req, err := http.NewRequestWithContext(ctx, http.MethodPost, endpoint, bytes.NewReader(payload))
	if err != nil {
		return "", err
	}
	req.Header.Set("Content-Type", "application/json")
	if profile.SendAPIKey && apiKey != "" {
		if style == "anthropic_messages" {
			req.Header.Set("x-api-key", apiKey)
			req.Header.Set("anthropic-version", "2023-06-01")
		} else {
			req.Header.Set("Authorization", "Bearer "+apiKey)
		}
	}

	resp, err := cli.Do(req)
	if err != nil {
		return "", err
	}
	defer resp.Body.Close()
	body, _ := io.ReadAll(io.LimitReader(resp.Body, 512*1024))
	if resp.StatusCode < 200 || resp.StatusCode >= 300 {
		return "", fmt.Errorf("HTTP %d: %s", resp.StatusCode, truncateStr(string(body), 280))
	}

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

func (s *Server) handleListAIModels(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	isAdmin := canConfigureAI(p)
	list := s.loadAIModelProfiles(r.Context())
	views := make([]map[string]any, 0, len(list))
	for _, m := range list {
		if !isAdmin && (!m.Enabled || !principalCanUseAIModel(p, m)) {
			continue
		}
		views = append(views, aiModelView(m, isAdmin))
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"models":       views,
		"policy":       s.loadAIPolicy(r.Context()),
		"presets":      aiProviderPresets,
		"canConfigure": isAdmin,
	})
}

func (s *Server) handleUpsertAIModel(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canConfigureAI(p) {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员可管理 AI 模型配置")
		return
	}
	var req struct {
		ID             string   `json:"id"`
		Name           string   `json:"name"`
		ProviderPreset string   `json:"providerPreset"`
		APIStyle       string   `json:"apiStyle"`
		BaseURL        string   `json:"baseUrl"`
		Model          string   `json:"model"`
		APIKey         string   `json:"apiKey"`
		ClearAPIKey    bool     `json:"clearApiKey"`
		SendAPIKey     *bool    `json:"sendApiKey"`
		Temperature    float64  `json:"temperature"`
		ContextTokens  int      `json:"contextTokens"`
		OutputTokens   int      `json:"outputTokens"`
		MaxRetries     int      `json:"maxRetries"`
		ProxyURL       string   `json:"proxyUrl"`
		IsDefault      bool     `json:"isDefault"`
		Enabled        *bool    `json:"enabled"`
		AllowedRoles   []string `json:"allowedRoles"`
		Description    string   `json:"description"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	baseURL := strings.TrimRight(strings.TrimSpace(req.BaseURL), "/")
	modelName := strings.TrimSpace(req.Model)
	if baseURL == "" || modelName == "" {
		writeError(w, http.StatusBadRequest, "missing_fields", "接口地址与模型名称不能为空")
		return
	}
	if parsed, err := url.Parse(baseURL); err != nil || (parsed.Scheme != "http" && parsed.Scheme != "https") {
		writeError(w, http.StatusBadRequest, "invalid_url", "接口地址必须为合法的 http/https URL")
		return
	}
	style := firstString(strings.TrimSpace(req.APIStyle), "chat_completions")
	if style != "chat_completions" && style != "openai_responses" && style != "anthropic_messages" {
		writeError(w, http.StatusBadRequest, "invalid_api_style", "不支持的接口协议类型")
		return
	}

	list := s.loadAIModelProfiles(r.Context())
	now := time.Now().UnixMilli()
	idx := -1
	if strings.TrimSpace(req.ID) != "" {
		for i := range list {
			if list[i].ID == strings.TrimSpace(req.ID) {
				idx = i
				break
			}
		}
	}
	var item AIModelProfile
	if idx >= 0 {
		item = list[idx]
	} else {
		item = AIModelProfile{
			ID:         firstString(strings.TrimSpace(req.ID), "ai-"+db.NewUUIDv7()),
			SendAPIKey: true,
			Enabled:    true,
			MaxRetries: 2,
			CreatedBy:  p.User.Username,
		}
	}
	item.Name = firstString(strings.TrimSpace(req.Name), modelName)
	item.ProviderPreset = firstString(strings.TrimSpace(req.ProviderPreset), "openai-compatible")
	item.APIStyle = style
	item.BaseURL = baseURL
	item.Model = modelName
	if req.SendAPIKey != nil {
		item.SendAPIKey = *req.SendAPIKey
	}
	if req.Temperature >= 0 && req.Temperature <= 2.0 {
		item.Temperature = req.Temperature
	}
	item.ContextTokens = req.ContextTokens
	item.OutputTokens = req.OutputTokens
	if req.MaxRetries >= 0 && req.MaxRetries <= 5 {
		item.MaxRetries = req.MaxRetries
	}
	item.ProxyURL = strings.TrimSpace(req.ProxyURL)
	if req.Enabled != nil {
		item.Enabled = *req.Enabled
	}
	if req.AllowedRoles != nil {
		item.AllowedRoles = req.AllowedRoles
	} else if item.AllowedRoles == nil {
		item.AllowedRoles = []string{}
	}
	item.Description = strings.TrimSpace(req.Description)
	item.UpdatedMs = now

	if req.ClearAPIKey {
		item.APIKeyEnc = ""
	} else if k := strings.TrimSpace(req.APIKey); k != "" {
		enc, err := s.vault.Encrypt([]byte(k))
		if err != nil {
			writeError(w, http.StatusInternalServerError, "encrypt_failed", err.Error())
			return
		}
		item.APIKeyEnc = enc
	}

	if req.IsDefault || len(list) == 0 {
		for i := range list {
			list[i].IsDefault = false
		}
		item.IsDefault = true
	}
	if idx >= 0 {
		list[idx] = item
	} else {
		list = append(list, item)
	}
	if err := s.saveAIModelProfiles(r.Context(), list); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "settings", "upsert_ai_model", "medium", clientIP(r), map[string]any{
		"modelId": item.ID, "name": item.Name, "model": item.Model, "apiStyle": item.APIStyle, "isDefault": item.IsDefault,
	})
	writeJSON(w, http.StatusOK, map[string]any{"model": aiModelView(item, true)})
}

func (s *Server) handleDeleteAIModel(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canConfigureAI(p) {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员可删除 AI 模型配置")
		return
	}
	id := r.PathValue("modelId")
	list := s.loadAIModelProfiles(r.Context())
	next := make([]AIModelProfile, 0, len(list))
	removedDefault := false
	found := false
	for _, m := range list {
		if m.ID == id {
			found = true
			if m.IsDefault {
				removedDefault = true
			}
			continue
		}
		next = append(next, m)
	}
	if !found {
		writeError(w, http.StatusNotFound, "not_found", "未找到指定 AI 模型配置")
		return
	}
	if removedDefault && len(next) > 0 {
		next[0].IsDefault = true
	}
	if err := s.saveAIModelProfiles(r.Context(), next); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "settings", "delete_ai_model", "medium", clientIP(r), map[string]any{"modelId": id})
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true})
}

func (s *Server) handleSetDefaultAIModel(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canConfigureAI(p) {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员可设置默认 AI 模型")
		return
	}
	id := r.PathValue("modelId")
	list := s.loadAIModelProfiles(r.Context())
	found := false
	for i := range list {
		if list[i].ID == id {
			list[i].IsDefault = true
			list[i].Enabled = true
			found = true
		} else {
			list[i].IsDefault = false
		}
	}
	if !found {
		writeError(w, http.StatusNotFound, "not_found", "未找到指定 AI 模型配置")
		return
	}
	if err := s.saveAIModelProfiles(r.Context(), list); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"defaultModelId": id})
}

func (s *Server) handleTestAIModel(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canConfigureAI(p) {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员可测试 AI 模型连通性")
		return
	}
	var req struct {
		ModelID     string  `json:"modelId"`
		APIStyle    string  `json:"apiStyle"`
		BaseURL     string  `json:"baseUrl"`
		Model       string  `json:"model"`
		APIKey      string  `json:"apiKey"`
		SendAPIKey  *bool   `json:"sendApiKey"`
		ProxyURL    string  `json:"proxyUrl"`
		Temperature float64 `json:"temperature"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	prof := AIModelProfile{
		APIStyle:    firstString(req.APIStyle, "chat_completions"),
		BaseURL:     req.BaseURL,
		Model:       firstString(req.Model, "gpt-4o-mini"),
		SendAPIKey:  true,
		ProxyURL:    req.ProxyURL,
		Temperature: req.Temperature,
	}
	apiKey := strings.TrimSpace(req.APIKey)
	if req.ModelID != "" {
		for _, m := range s.loadAIModelProfiles(r.Context()) {
			if m.ID == req.ModelID {
				prof = m
				if req.BaseURL != "" {
					prof.BaseURL = req.BaseURL
				}
				if req.Model != "" {
					prof.Model = req.Model
				}
				if req.APIStyle != "" {
					prof.APIStyle = req.APIStyle
				}
				if req.ProxyURL != "" {
					prof.ProxyURL = req.ProxyURL
				}
				if apiKey == "" && m.APIKeyEnc != "" {
					if dec, err := s.vault.Decrypt(m.APIKeyEnc); err == nil {
						apiKey = string(dec)
					}
				}
				break
			}
		}
	}
	if req.SendAPIKey != nil {
		prof.SendAPIKey = *req.SendAPIKey
	}
	start := time.Now()
	testCtx, cancel := context.WithTimeout(r.Context(), 20*time.Second)
	defer cancel()
	reply, err := callLLMProvider(testCtx, prof, apiKey, "Reply concisely with OK.", []map[string]string{
		{"role": "user", "content": "ping"},
	}, 32)
	latency := time.Since(start).Milliseconds()
	if err != nil {
		writeJSON(w, http.StatusOK, map[string]any{"ok": false, "latencyMs": latency, "error": err.Error()})
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "latencyMs": latency, "replyPreview": truncateStr(strings.TrimSpace(reply), 120)})
}

func (s *Server) handleDiscoverAIModels(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canConfigureAI(p) {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员可拉取远端模型列表")
		return
	}
	var req struct {
		ModelID  string `json:"modelId"`
		APIStyle string `json:"apiStyle"`
		BaseURL  string `json:"baseUrl"`
		APIKey   string `json:"apiKey"`
		ProxyURL string `json:"proxyUrl"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	baseURL := req.BaseURL
	apiKey := strings.TrimSpace(req.APIKey)
	style := firstString(req.APIStyle, "chat_completions")
	proxyURL := req.ProxyURL
	if req.ModelID != "" {
		for _, m := range s.loadAIModelProfiles(r.Context()) {
			if m.ID == req.ModelID {
				if baseURL == "" {
					baseURL = m.BaseURL
				}
				if style == "" {
					style = m.APIStyle
				}
				if proxyURL == "" {
					proxyURL = m.ProxyURL
				}
				if apiKey == "" && m.APIKeyEnc != "" {
					if dec, err := s.vault.Decrypt(m.APIKeyEnc); err == nil {
						apiKey = string(dec)
					}
				}
				break
			}
		}
	}
	modelsURL := normalizeLLMModelsListURL(baseURL)
	if modelsURL == "" {
		writeJSON(w, http.StatusOK, map[string]any{"ok": false, "models": []string{}, "error": "请先填写接口地址"})
		return
	}
	httpReq, err := http.NewRequestWithContext(r.Context(), http.MethodGet, modelsURL, nil)
	if err != nil {
		writeJSON(w, http.StatusOK, map[string]any{"ok": false, "models": []string{}, "error": err.Error()})
		return
	}
	if apiKey != "" {
		if style == "anthropic_messages" {
			httpReq.Header.Set("x-api-key", apiKey)
			httpReq.Header.Set("anthropic-version", "2023-06-01")
		} else {
			httpReq.Header.Set("Authorization", "Bearer "+apiKey)
		}
	}
	cli := buildLLMHTTPClient(proxyURL, 15*time.Second)
	resp, err := cli.Do(httpReq)
	if err != nil {
		writeJSON(w, http.StatusOK, map[string]any{"ok": false, "models": []string{}, "error": err.Error()})
		return
	}
	defer resp.Body.Close()
	body, _ := io.ReadAll(io.LimitReader(resp.Body, 512*1024))
	if resp.StatusCode < 200 || resp.StatusCode >= 300 {
		writeJSON(w, http.StatusOK, map[string]any{"ok": false, "models": []string{}, "error": fmt.Sprintf("HTTP %d: %s", resp.StatusCode, truncateStr(string(body), 240))})
		return
	}
	var parsed struct {
		Data   []struct{ ID string `json:"id"` }     `json:"data"`
		Models []struct{ Name string `json:"name"` } `json:"models"`
	}
	if err := json.Unmarshal(body, &parsed); err != nil {
		writeJSON(w, http.StatusOK, map[string]any{"ok": false, "models": []string{}, "error": "响应不是合法的 JSON 模型列表"})
		return
	}
	seen := map[string]bool{}
	models := make([]string, 0)
	for _, d := range parsed.Data {
		if d.ID != "" && !seen[d.ID] {
			seen[d.ID] = true
			models = append(models, d.ID)
		}
	}
	for _, m := range parsed.Models {
		if m.Name != "" && !seen[m.Name] {
			seen[m.Name] = true
			models = append(models, m.Name)
		}
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "models": models})
}

func (s *Server) handleGetAIPolicy(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, s.loadAIPolicy(r.Context()))
}

func (s *Server) handlePutAIPolicy(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canConfigureAI(p) {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员可修改全局 AI 策略")
		return
	}
	var pol AIAssistantPolicy
	if err := decodeJSON(r, &pol); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if err := s.saveAIPolicy(r.Context(), pol); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "settings", "update_ai_policy", "medium", clientIP(r), map[string]any{
		"enabled": pol.Enabled, "allowedEnvTiers": pol.AllowedEnvTiers, "maskPii": pol.MaskPIIInContext,
	})
	writeJSON(w, http.StatusOK, pol)
}
