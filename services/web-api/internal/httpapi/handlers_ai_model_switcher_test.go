package httpapi

import (
	"bytes"
	"context"
	"encoding/json"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestAIModelSwitcherDiscoveryAndOverrides(t *testing.T) {
	var capturedChat map[string]any
	llmMock := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/v1/models":
			if r.Header.Get("Authorization") != "Bearer sk-switch-test" {
				http.Error(w, "unauthorized", http.StatusUnauthorized)
				return
			}
			w.Header().Set("Content-Type", "application/json")
			_, _ = w.Write([]byte(`{"data":[{"id":"deepseek-chat"},{"id":"deepseek-reasoner"}]}`))
		case "/v1/chat/completions":
			body, _ := io.ReadAll(r.Body)
			_ = json.Unmarshal(body, &capturedChat)
			w.Header().Set("Content-Type", "text/event-stream")
			_, _ = w.Write([]byte("data: {\"choices\":[{\"delta\":{\"content\":\"OK\"}}]}\n\n"))
			_, _ = w.Write([]byte("data: [DONE]\n\n"))
		default:
			http.NotFound(w, r)
		}
	}))
	defer llmMock.Close()

	mockW := &worker.MockClient{}
	ts, st, _ := setupTestServerWithMock(t, mockW)
	adminTok, _, _ := bootstrapAndCreateTwoAssets(t, ts, false, "dev")
	client := ts.Client()

	// Create saved DeepSeek model profile usable by developer role.
	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/models", adminTok, map[string]any{
		"name":           "测试 DeepSeek",
		"providerPreset": "deepseek",
		"apiStyle":       "chat_completions",
		"baseUrl":        llmMock.URL + "/v1",
		"model":          "deepseek-chat",
		"apiKey":         "sk-switch-test",
		"temperature":    0.2,
		"outputTokens":   1024,
		"allowedRoles":   []string{"developer"},
		"isDefault":      true,
		"enabled":        true,
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("create model failed (%d): %s", resp.StatusCode, string(raw))
	}
	var created struct {
		Model struct {
			ID string `json:"id"`
		} `json:"model"`
	}
	_ = json.Unmarshal(raw, &created)
	if created.Model.ID == "" {
		t.Fatalf("empty model id: %s", string(raw))
	}

	// Create non-admin developer user.
	devRole, err := st.GetRoleByCode(context.Background(), "developer")
	if err != nil {
		t.Fatalf("GetRoleByCode: %v", err)
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", adminTok, map[string]any{
		"username": "aidev", "displayName": "AI Dev", "email": "aidev@quesail.io",
		"password": "DevStrong!2026", "mustResetPw": false, "roleIds": []string{devRole.ID},
	})
	if resp.StatusCode != http.StatusCreated {
		t.Fatalf("create dev user failed (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
		"mode": "local", "username": "aidev", "password": "DevStrong!2026",
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("dev login failed (%d): %s", resp.StatusCode, string(raw))
	}
	var loginOut struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &loginOut)
	devTok := loginOut.AccessToken

	// 1. Authorized developer can discover remote models for saved modelId.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/models/discover", devTok, map[string]any{
		"modelId": created.Model.ID,
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("dev discover failed (%d): %s", resp.StatusCode, string(raw))
	}
	if !strings.Contains(string(raw), "deepseek-reasoner") {
		t.Fatalf("expected discovered models, got: %s", string(raw))
	}

	// 2. Non-admin developer cannot pass custom baseUrl (SSRF guard).
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/models/discover", devTok, map[string]any{
		"modelId": created.Model.ID,
		"baseUrl": "http://127.0.0.1:9999/v1",
	})
	if resp.StatusCode != http.StatusForbidden {
		t.Fatalf("expected 403 for non-admin custom baseUrl, got %d: %s", resp.StatusCode, string(raw))
	}

	// 3. Per-request modelName & reasoningEffort override works in chat/stream and omits temperature.
	payloadBytes, _ := json.Marshal(map[string]any{
		"mode":             "chat",
		"prompt":           "ping",
		"modelId":          created.Model.ID,
		"modelName":        "deepseek-reasoner",
		"reasoningEffort":  "high",
		"autoFetchContext": false,
	})
	req, _ := http.NewRequest(http.MethodPost, ts.URL+"/api/v1/ai/chat/stream", bytes.NewReader(payloadBytes))
	req.Header.Set("Content-Type", "application/json")
	req.Header.Set("Authorization", "Bearer "+devTok)
	sresp, err := client.Do(req)
	if err != nil {
		t.Fatalf("chat stream request failed: %v", err)
	}
	sbody, _ := io.ReadAll(sresp.Body)
	_ = sresp.Body.Close()
	if sresp.StatusCode != http.StatusOK {
		t.Fatalf("chat stream failed (%d): %s", sresp.StatusCode, string(sbody))
	}
	if gotModel, _ := capturedChat["model"].(string); gotModel != "deepseek-reasoner" {
		t.Fatalf("expected model override deepseek-reasoner, got: %v", capturedChat["model"])
	}
	if gotEffort, _ := capturedChat["reasoning_effort"].(string); gotEffort != "high" {
		t.Fatalf("expected reasoning_effort=high, got: %v", capturedChat["reasoning_effort"])
	}
	if _, hasTemp := capturedChat["temperature"]; hasTemp {
		t.Fatalf("expected temperature omitted when reasoning_effort is set, got: %v", capturedChat["temperature"])
	}
	if gotMax, _ := capturedChat["max_tokens"].(float64); gotMax != 8192 {
		t.Fatalf("expected max_tokens bumped to 8192 for reasoning, got: %v", capturedChat["max_tokens"])
	}
	if !strings.Contains(string(sbody), "deepseek-reasoner") {
		t.Fatalf("expected provider label in SSE stream to include overridden model, got: %s", string(sbody))
	}
}
