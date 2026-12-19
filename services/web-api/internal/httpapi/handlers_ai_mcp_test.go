package httpapi

import (
	"context"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestAdminAIModelsAndMultiProtocolChat(t *testing.T) {
	openAIHits := 0
	anthropicHits := 0
	llmMock := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/v1/models":
			w.Header().Set("Content-Type", "application/json")
			_, _ = w.Write([]byte(`{"data":[{"id":"mock-gpt-4.1"},{"id":"mock-reasoner"}]}`))
		case "/v1/chat/completions":
			openAIHits++
			if r.Header.Get("Authorization") != "Bearer sk-openai-test" {
				http.Error(w, "bad auth", http.StatusUnauthorized)
				return
			}
			w.Header().Set("Content-Type", "application/json")
			_, _ = w.Write([]byte("{\"choices\":[{\"message\":{\"content\":\"OpenAI OK\\n```sql\\nSELECT 1;\\n```\"}}]}"))
		case "/v1/messages":
			anthropicHits++
			if r.Header.Get("x-api-key") != "sk-claude-test" {
				http.Error(w, "bad auth", http.StatusUnauthorized)
				return
			}
			w.Header().Set("Content-Type", "application/json")
			_, _ = w.Write([]byte("{\"content\":[{\"type\":\"text\",\"text\":\"Anthropic OK\\n```sql\\nSELECT 2;\\n```\"}]}"))
		default:
			http.NotFound(w, r)
		}
	}))
	defer llmMock.Close()

	mockW := &worker.MockClient{}
	ts, _, _ := setupTestServerWithMock(t, mockW)
	token, srcID, _ := bootstrapAndCreateTwoAssets(t, ts, false, "dev")
	client := ts.Client()

	// Create OpenAI Chat Completions model
	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/models", token, map[string]any{
		"name":           "OpenAI Mock",
		"providerPreset": "openai-compatible",
		"apiStyle":       "chat_completions",
		"baseUrl":        llmMock.URL + "/v1",
		"model":          "mock-gpt-4.1",
		"apiKey":         "sk-openai-test",
		"temperature":    0.2,
		"isDefault":      true,
		"enabled":        true,
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("create openai model failed (%d): %s", resp.StatusCode, string(raw))
	}
	var oaiOut struct {
		Model struct {
			ID        string `json:"id"`
			HasAPIKey bool   `json:"hasApiKey"`
		} `json:"model"`
	}
	_ = json.Unmarshal(raw, &oaiOut)
	if !oaiOut.Model.HasAPIKey || strings.Contains(string(raw), "sk-openai-test") || strings.Contains(string(raw), "apiKeyEnc") {
		t.Fatalf("expected apiKey encrypted & hidden, got: %s", string(raw))
	}

	// Create Anthropic Messages model restricted to dba/super_admin
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/models", token, map[string]any{
		"name":           "Claude Mock",
		"providerPreset": "anthropic",
		"apiStyle":       "anthropic_messages",
		"baseUrl":        llmMock.URL + "/v1/messages",
		"model":          "claude-sonnet-4",
		"apiKey":         "sk-claude-test",
		"allowedRoles":   []string{"super_admin", "dba"},
		"enabled":        true,
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("create anthropic model failed (%d): %s", resp.StatusCode, string(raw))
	}
	var antOut struct {
		Model struct {
			ID string `json:"id"`
		} `json:"model"`
	}
	_ = json.Unmarshal(raw, &antOut)

	// Discover models
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/models/discover", token, map[string]any{
		"modelId": oaiOut.Model.ID,
	})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "mock-gpt-4.1") {
		t.Fatalf("discover models failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Test connectivity
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/models/test", token, map[string]any{
		"modelId": antOut.Model.ID,
	})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), `"ok":true`) {
		t.Fatalf("test anthropic model failed (%d): %s", resp.StatusCode, string(raw))
	}

	// List models never leaks secrets
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/ai/models", token, nil)
	if resp.StatusCode != http.StatusOK || strings.Contains(string(raw), "sk-openai-test") || strings.Contains(string(raw), "sk-claude-test") {
		t.Fatalf("list models leaked secrets or failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Chat routes to OpenAI default
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/chat", token, map[string]any{
		"assetId": srcID, "mode": "chat", "prompt": "hi", "autoFetchContext": false,
	})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "OpenAI OK") || openAIHits == 0 {
		t.Fatalf("expected OpenAI chat routing (%d): %s", resp.StatusCode, string(raw))
	}

	// Chat routes to Anthropic by modelId
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/chat", token, map[string]any{
		"assetId": srcID, "mode": "chat", "modelId": antOut.Model.ID, "prompt": "hi", "autoFetchContext": false,
	})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "Anthropic OK") || anthropicHits < 2 {
		t.Fatalf("expected Anthropic chat routing (%d): %s", resp.StatusCode, string(raw))
	}

	// Disable AI globally -> 403
	resp, raw = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/ai/policy", token, map[string]any{
		"enabled": false, "allowedEnvTiers": []string{"dev"},
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("disable ai policy failed (%d): %s", resp.StatusCode, string(raw))
	}
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/chat", token, map[string]any{
		"assetId": srcID, "mode": "chat", "prompt": "hi",
	})
	if resp.StatusCode != http.StatusForbidden {
		t.Fatalf("expected 403 when AI disabled globally, got %d", resp.StatusCode)
	}
}

func TestWebMCPServerPermissionsAndTools(t *testing.T) {
	mockW := &worker.MockClient{
		QueryFn: func(_ context.Context, _ worker.QueryParams) (worker.QueryResult, error) {
			return worker.QueryResult{
				Columns:   []string{"id", "phone"},
				Rows:      [][]any{{1, "13800138000"}},
				ElapsedMs: 12,
			}, nil
		},
		PolicyCheckFn: func(_ context.Context, _ worker.PolicyCheckParams) (worker.PolicyCheckResult, error) {
			return worker.PolicyCheckResult{Allowed: true}, nil
		},
	}

	ts, st, _ := setupTestServerWithMock(t, mockW)
	adminTok, devAssetID, _ := bootstrapAndCreateTwoAssets(t, ts, false, "dev")
	client := ts.Client()

	// Create a prod asset to verify production clamping
	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", adminTok, map[string]any{
		"assetName": "prod-pg", "assetKind": "database", "driverKey": "postgresql",
		"host": "127.0.0.1", "port": 5432, "dbName": "prod_db", "username": "app",
		"password": "pw", "envTier": "prod",
	})
	if resp.StatusCode != http.StatusCreated && resp.StatusCode != http.StatusOK {
		t.Fatalf("create prod asset failed (%d): %s", resp.StatusCode, string(raw))
	}
	var prodOut struct {
		ID    string   `json:"id"`
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &prodOut)
	prodAssetID := prodOut.ID
	if prodAssetID == "" {
		prodAssetID = prodOut.Asset.ID
	}

	// Configure MCP policy: request full_access on prod -> must clamp to read_only (limit="production")
	allowTrue := true
	resp, raw = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/admin/mcp/policy", adminTok, map[string]any{
		"enabled":              true,
		"defaultPermission":    "read_only",
		"defaultAllDatabases":  true,
		"maskSensitiveResults": true,
		"auditEnabled":         true,
		"queryTimeoutSeconds":  15,
		"maxRows":              100,
		"disabledTools":        []string{},
		"connectionPolicies": map[string]any{
			devAssetID:  map[string]any{"permission": "data_write", "allowWriteReview": allowTrue, "allowAiContext": allowTrue},
			prodAssetID: map[string]any{"permission": "full_access", "allowWriteReview": allowTrue, "allowAiContext": allowTrue},
		},
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("put mcp policy failed (%d): %s", resp.StatusCode, string(raw))
	}
	var polOut struct {
		EffectiveMatrix []struct {
			AssetID          string `json:"assetId"`
			Effective        string `json:"effective"`
			Limit            string `json:"limit"`
			AllowWriteReview bool   `json:"allowWriteReview"`
		} `json:"effectiveMatrix"`
	}
	_ = json.Unmarshal(raw, &polOut)
	foundProdClamped := false
	for _, row := range polOut.EffectiveMatrix {
		if row.AssetID == prodAssetID {
			if row.Effective != "read_only" || row.Limit != "production" || !row.AllowWriteReview {
				t.Fatalf("expected prod clamped to read_only/production with review enabled, got %+v", row)
			}
			foundProdClamped = true
		}
	}
	if !foundProdClamped {
		t.Fatalf("prod asset missing from effectiveMatrix: %+v", polOut.EffectiveMatrix)
	}

	// Issue scoped MCP token
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/admin/mcp/tokens", adminTok, map[string]any{
		"name":            "ci-token",
		"maxPermission":   "read_only",
		"allowedAssetIds": []string{devAssetID, prodAssetID},
		"expireDays":      7,
	})
	if resp.StatusCode != http.StatusCreated {
		t.Fatalf("create mcp token failed (%d): %s", resp.StatusCode, string(raw))
	}
	var tokOut struct {
		Item  db.MCPToken `json:"item"`
		Token string      `json:"token"`
	}
	_ = json.Unmarshal(raw, &tokOut)
	if !strings.HasPrefix(tokOut.Token, "qs_mcp_") {
		t.Fatalf("expected qs_mcp_ token prefix, got %q", tokOut.Token)
	}

	// initialize
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/mcp", tokOut.Token, map[string]any{
		"jsonrpc": "2.0", "id": 1, "method": "initialize",
		"params": map[string]any{"protocolVersion": "2025-11-25"},
	})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "quesail-web") {
		t.Fatalf("mcp initialize failed (%d): %s", resp.StatusCode, string(raw))
	}

	// tools/list
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/mcp", tokOut.Token, map[string]any{
		"jsonrpc": "2.0", "id": 2, "method": "tools/list",
	})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "quesail_query") || !strings.Contains(string(raw), "quesail_propose_sql") {
		t.Fatalf("mcp tools/list failed (%d): %s", resp.StatusCode, string(raw))
	}

	// quesail_query blocks write SQL
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/mcp", tokOut.Token, map[string]any{
		"jsonrpc": "2.0", "id": 3, "method": "tools/call",
		"params": map[string]any{"name": "quesail_query", "arguments": map[string]any{"connection": devAssetID, "sql": "DELETE FROM users"}},
	})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "READ_ONLY_QUERY") {
		t.Fatalf("expected READ_ONLY_QUERY error, got (%d): %s", resp.StatusCode, string(raw))
	}

	// quesail_query succeeds on SELECT
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/mcp", tokOut.Token, map[string]any{
		"jsonrpc": "2.0", "id": 4, "method": "tools/call",
		"params": map[string]any{"name": "quesail_query", "arguments": map[string]any{"connection": devAssetID, "sql": "SELECT id, phone FROM users"}},
	})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), `"isError":false`) {
		t.Fatalf("expected quesail_query ok, got (%d): %s", resp.StatusCode, string(raw))
	}

	// quesail_propose_sql submits a real change ticket on prod
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/mcp", tokOut.Token, map[string]any{
		"jsonrpc": "2.0", "id": 5, "method": "tools/call",
		"params": map[string]any{
			"name": "quesail_propose_sql",
			"arguments": map[string]any{
				"connection": prodAssetID, "title": "MCP prod change", "sql": "UPDATE orders SET status='done' WHERE id=1;", "reason": "mcp test",
			},
		},
	})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "ticketNo") {
		t.Fatalf("expected quesail_propose_sql ticket created, got (%d): %s", resp.StatusCode, string(raw))
	}

	// Audit log recorded calls
	audits, err := st.ListMCPAuditRecords(context.Background(), 20)
	if err != nil || len(audits) < 3 {
		t.Fatalf("expected >= 3 MCP audit records, got %d (err=%v)", len(audits), err)
	}

	// Revoke token -> 401
	resp, _ = doJSON(t, client, http.MethodDelete, ts.URL+"/api/v1/admin/mcp/tokens/"+tokOut.Item.ID, adminTok, nil)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("revoke mcp token failed: %d", resp.StatusCode)
	}
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/mcp", tokOut.Token, map[string]any{
		"jsonrpc": "2.0", "id": 6, "method": "ping",
	})
	if resp.StatusCode != http.StatusUnauthorized {
		t.Fatalf("expected revoked token to return 401, got %d", resp.StatusCode)
	}
}

func TestAIP0RedactionRetryFallbackHeadersAndStream(t *testing.T) {
	retryAttempts := 0
	capturedPrompt := ""
	primaryAlwaysFail := false
	llmMock := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/primary/chat/completions":
			if r.Header.Get("X-Tenant-Id") != "acme" {
				http.Error(w, "missing custom header", http.StatusBadRequest)
				return
			}
			var body struct {
				Stream   bool `json:"stream"`
				Messages []struct {
					Role    string `json:"role"`
					Content string `json:"content"`
				} `json:"messages"`
			}
			_ = json.NewDecoder(r.Body).Decode(&body)
			for _, m := range body.Messages {
				capturedPrompt += m.Content + "\n"
			}
			if primaryAlwaysFail {
				http.Error(w, "primary down", http.StatusInternalServerError)
				return
			}
			if body.Stream {
				w.Header().Set("Content-Type", "text/event-stream")
				fl, _ := w.(http.Flusher)
				_, _ = w.Write([]byte("data: {\"choices\":[{\"delta\":{\"content\":\"Hel\"}}]}\n\n"))
				if fl != nil {
					fl.Flush()
				}
				_, _ = w.Write([]byte("data: {\"choices\":[{\"delta\":{\"content\":\"lo\\n```sql\\nSELECT 42;\\n```\"}}]}\n\n"))
				_, _ = w.Write([]byte("data: [DONE]\n\n"))
				if fl != nil {
					fl.Flush()
				}
				return
			}
			retryAttempts++
			if retryAttempts < 3 {
				http.Error(w, "temporary overload", http.StatusServiceUnavailable)
				return
			}
			w.Header().Set("Content-Type", "application/json")
			_, _ = w.Write([]byte("{\"choices\":[{\"message\":{\"content\":\"Recovered OK\"}}]}"))
		case "/fallback/chat/completions":
			w.Header().Set("Content-Type", "application/json")
			_, _ = w.Write([]byte("{\"choices\":[{\"message\":{\"content\":\"Fallback Model OK\"}}]}"))
		default:
			http.NotFound(w, r)
		}
	}))
	defer llmMock.Close()

	mockW := &worker.MockClient{}
	ts, _, _ := setupTestServerWithMock(t, mockW)
	token, srcID, _ := bootstrapAndCreateTwoAssets(t, ts, false, "dev")
	client := ts.Client()

	// Create primary model with custom header + maxRetries=2
	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/models", token, map[string]any{
		"name":           "Primary Model",
		"providerPreset": "openai-compatible",
		"apiStyle":       "chat_completions",
		"baseUrl":        llmMock.URL + "/primary",
		"model":          "p-model",
		"apiKey":         "sk-primary-test",
		"customHeaders":  map[string]string{"X-Tenant-Id": "acme"},
		"maxRetries":     2,
		"isDefault":      true,
		"enabled":        true,
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("create primary failed (%d): %s", resp.StatusCode, string(raw))
	}
	if strings.Contains(string(raw), "acme") {
		t.Fatalf("expected custom header value encrypted/hidden, got: %s", string(raw))
	}
	if !strings.Contains(string(raw), "X-Tenant-Id") {
		t.Fatalf("expected customHeaderKeys to expose key name, got: %s", string(raw))
	}

	// Create secondary fallback model
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/models", token, map[string]any{
		"name":           "Fallback Model",
		"providerPreset": "openai-compatible",
		"apiStyle":       "chat_completions",
		"baseUrl":        llmMock.URL + "/fallback",
		"model":          "f-model",
		"apiKey":         "sk-fallback-test",
		"enabled":        true,
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("create fallback failed (%d): %s", resp.StatusCode, string(raw))
	}
	var fbOut struct {
		Model struct {
			ID string `json:"id"`
		} `json:"model"`
	}
	_ = json.Unmarshal(raw, &fbOut)

	// Configure global policy with PII masking + fallbackModelId
	resp, raw = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/ai/policy", token, map[string]any{
		"enabled":          true,
		"maskPiiInContext": true,
		"allowedEnvTiers":  []string{"dev"},
		"fallbackModelId":  fbOut.Model.ID,
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("put policy failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 1. Retry (503 -> 503 -> 200) + Custom Header + PII Redaction
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/chat", token, map[string]any{
		"assetId":          srcID,
		"mode":             "chat",
		"prompt":           "联系 13812345678 或 alice@example.com",
		"currentSql":       "SELECT * FROM u WHERE password='SuperSecret123'",
		"autoFetchContext": false,
	})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "Recovered OK") || retryAttempts != 3 {
		t.Fatalf("expected retry recovery on 3rd attempt (got %d attempts, status %d): %s", retryAttempts, resp.StatusCode, string(raw))
	}
	if strings.Contains(capturedPrompt, "13812345678") || strings.Contains(capturedPrompt, "alice@example.com") || strings.Contains(capturedPrompt, "SuperSecret123") {
		t.Fatalf("PII leaked to outbound LLM: %s", capturedPrompt)
	}
	var chatOut struct {
		Context struct {
			RedactedCount int `json:"redactedCount"`
		} `json:"context"`
	}
	_ = json.Unmarshal(raw, &chatOut)
	if chatOut.Context.RedactedCount < 3 {
		t.Fatalf("expected >= 3 redacted items, got %d", chatOut.Context.RedactedCount)
	}

	// 2. SSE Stream test
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/chat/stream", token, map[string]any{
		"assetId":          srcID,
		"mode":             "generate_sql",
		"prompt":           "test stream",
		"autoFetchContext": false,
	})
	streamBody := string(raw)
	if resp.StatusCode != http.StatusOK || !strings.Contains(streamBody, "event: meta") || !strings.Contains(streamBody, "event: delta") || !strings.Contains(streamBody, "SELECT 42;") {
		t.Fatalf("unexpected SSE stream response (%d): %s", resp.StatusCode, streamBody)
	}

	// 3. Fallback model takeover when primary persistently returns 500
	primaryAlwaysFail = true
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/chat", token, map[string]any{
		"assetId":          srcID,
		"mode":             "chat",
		"prompt":           "hi fallback",
		"autoFetchContext": false,
	})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "Fallback Model OK") || !strings.Contains(string(raw), "fallbackFrom") {
		t.Fatalf("expected fallback model takeover (%d): %s", resp.StatusCode, string(raw))
	}
}

func TestMCPStatementLimitAndWriteConfirmation(t *testing.T) {
	mockW := &worker.MockClient{
		QueryFn: func(_ context.Context, _ worker.QueryParams) (worker.QueryResult, error) {
			return worker.QueryResult{Columns: []string{"ok"}, Rows: [][]any{{1}}, AffectedRows: 1}, nil
		},
	}
	ts, _, _ := setupTestServerWithMock(t, mockW)
	adminTok, devAssetID, _ := bootstrapAndCreateTwoAssets(t, ts, false, "dev")
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/admin/mcp/policy", adminTok, map[string]any{
		"enabled":                  true,
		"defaultPermission":        "data_write",
		"defaultAllDatabases":      true,
		"requireWriteConfirmation": true,
		"queryStatementLimit":      1,
		"queryTimeoutSeconds":      15,
		"maxRows":                  100,
		"connectionPolicies": map[string]any{
			devAssetID: map[string]any{"permission": "data_write"},
		},
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("put mcp policy failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Multi-statement blocked
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/mcp", adminTok, map[string]any{
		"jsonrpc": "2.0", "id": 1, "method": "tools/call",
		"params": map[string]any{"name": "quesail_query", "arguments": map[string]any{"connection": devAssetID, "sql": "SELECT 1; SELECT 2;"}},
	})
	if !strings.Contains(string(raw), "STATEMENT_LIMIT_EXCEEDED") {
		t.Fatalf("expected STATEMENT_LIMIT_EXCEEDED, got: %s", string(raw))
	}

	// Semicolon inside string literal allowed
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/mcp", adminTok, map[string]any{
		"jsonrpc": "2.0", "id": 2, "method": "tools/call",
		"params": map[string]any{"name": "quesail_query", "arguments": map[string]any{"connection": devAssetID, "sql": "SELECT 'a;b'"}},
	})
	if !strings.Contains(string(raw), `"isError":false`) {
		t.Fatalf("expected quoted semicolon query allowed, got: %s", string(raw))
	}

	// Unconfirmed write rejected
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/mcp", adminTok, map[string]any{
		"jsonrpc": "2.0", "id": 3, "method": "tools/call",
		"params": map[string]any{"name": "quesail_execute", "arguments": map[string]any{"connection": devAssetID, "sql": "UPDATE t SET a=1 WHERE id=1"}},
	})
	if !strings.Contains(string(raw), "WRITE_CONFIRMATION_REQUIRED") {
		t.Fatalf("expected WRITE_CONFIRMATION_REQUIRED, got: %s", string(raw))
	}

	// Confirmed write succeeds on dev
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/mcp", adminTok, map[string]any{
		"jsonrpc": "2.0", "id": 4, "method": "tools/call",
		"params": map[string]any{"name": "quesail_execute", "arguments": map[string]any{"connection": devAssetID, "sql": "UPDATE t SET a=1 WHERE id=1", "confirmed": true}},
	})
	if !strings.Contains(string(raw), `"isError":false`) {
		t.Fatalf("expected confirmed write to succeed, got: %s", string(raw))
	}
}
