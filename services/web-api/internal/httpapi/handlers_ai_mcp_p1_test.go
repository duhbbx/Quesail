package httpapi

import (
	"context"
	"encoding/json"
	"net/http"
	"strings"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestAISessionsAuditAndDailyQuota(t *testing.T) {
	mockW := &worker.MockClient{}
	ts, st, _ := setupTestServerWithMock(t, mockW)
	adminTok, devAssetID, _ := bootstrapAndCreateTwoAssets(t, ts, false, "dev")
	client := ts.Client()

	// Look up developer role ID
	roles, _ := st.ListRoles(context.Background())
	devRoleID := ""
	for _, r := range roles {
		if r.RoleCode == "developer" {
			devRoleID = r.ID
			break
		}
	}
	// Create developer user to test daily quota & session isolation
	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", adminTok, map[string]any{
		"username": "dev_bob", "displayName": "Bob", "email": "bob@example.com", "password": "StrongPassword!123",
		"roleIds": []string{devRoleID}, "isActive": true, "mustResetPw": false,
	})
	if resp.StatusCode != http.StatusCreated && resp.StatusCode != http.StatusOK {
		t.Fatalf("create dev_bob failed (%d): %s", resp.StatusCode, string(raw))
	}
	var bobOut struct {
		ID   string  `json:"id"`
		User db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &bobOut)
	bobID := bobOut.ID
	if bobID == "" {
		bobID = bobOut.User.ID
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
		"username": "dev_bob", "password": "StrongPassword!123",
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("login dev_bob failed (%d): %s", resp.StatusCode, string(raw))
	}
	var loginOut struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &loginOut)
	bobTok := loginOut.AccessToken

	// Admin creates a session
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/sessions", adminTok, map[string]any{
		"title":   "Admin Tuning",
		"assetId": devAssetID,
		"messages": []map[string]any{
			{"id": "1", "role": "user", "text": "优化订单查询"},
		},
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("save admin session failed (%d): %s", resp.StatusCode, string(raw))
	}
	var sOut struct {
		Session db.AIChatSession `json:"session"`
	}
	_ = json.Unmarshal(raw, &sOut)

	// Bob cannot see or delete admin's session
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/ai/sessions", bobTok, nil)
	if strings.Contains(string(raw), sOut.Session.ID) {
		t.Fatalf("expected session isolation, bob saw admin session: %s", string(raw))
	}
	resp, _ = doJSON(t, client, http.MethodDelete, ts.URL+"/api/v1/ai/sessions/"+sOut.Session.ID, bobTok, nil)
	if resp.StatusCode != http.StatusForbidden {
		t.Fatalf("expected 403 deleting another user's session, got %d", resp.StatusCode)
	}

	// Set dailyQuotaPerUser=1 -> Bob gets 1 success then 429
	resp, raw = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/ai/policy", adminTok, map[string]any{
		"enabled": true, "dailyQuotaPerUser": 1, "allowedEnvTiers": []string{"dev"},
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("put policy failed (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/chat", bobTok, map[string]any{
		"assetId": devAssetID, "mode": "chat", "prompt": "hi", "autoFetchContext": false,
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("expected bob's 1st AI call 200, got %d: %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/chat", bobTok, map[string]any{
		"assetId": devAssetID, "mode": "chat", "prompt": "hi again", "autoFetchContext": false,
	})
	if resp.StatusCode != http.StatusTooManyRequests {
		t.Fatalf("expected bob's 2nd AI call 429, got %d: %s", resp.StatusCode, string(raw))
	}

	// Admin audit & stats reflect call
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/admin/ai/audit", adminTok, nil)
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "dev_bob") {
		t.Fatalf("expected ai audit with dev_bob (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/admin/ai/stats", adminTok, nil)
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), `"totalCalls":1`) {
		t.Fatalf("expected ai stats totalCalls=1 (%d): %s", resp.StatusCode, string(raw))
	}
	_ = st
	_ = bobID
}

func TestMCPP1ToolsResourcesPromptsSimulatePlaygroundAndSelfTokens(t *testing.T) {
	mockW := &worker.MockClient{
		SchemaFn: func(_ context.Context, _ worker.SchemaParams) (worker.SchemaResult, error) {
			return worker.SchemaResult{
				Databases: []string{"app_db", "analytics_db"},
				Tables: []worker.SchemaTable{
					{Schema: "public", Name: "orders", Columns: []worker.SchemaColumn{{Name: "order_id", Type: "bigint"}}},
				},
			}, nil
		},
		QueryFn: func(_ context.Context, _ worker.QueryParams) (worker.QueryResult, error) {
			return worker.QueryResult{Columns: []string{"order_id"}, Rows: [][]any{{101}}, ElapsedMs: 5}, nil
		},
	}
	ts, _, _ := setupTestServerWithMock(t, mockW)
	adminTok, devAssetID, _ := bootstrapAndCreateTwoAssets(t, ts, false, "dev")
	client := ts.Client()

	// Create developer user for self-service token clamping test
	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", adminTok, map[string]any{
		"username": "dev_eve", "displayName": "Eve", "email": "eve@example.com", "password": "StrongPassword!123",
		"roleCodes": []string{"developer"}, "isActive": true, "mustResetPw": false,
	})
	if resp.StatusCode != http.StatusCreated && resp.StatusCode != http.StatusOK {
		t.Fatalf("create dev_eve failed (%d): %s", resp.StatusCode, string(raw))
	}
	_, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
		"username": "dev_eve", "password": "StrongPassword!123",
	})
	var loginOut struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &loginOut)
	eveTok := loginOut.AccessToken

	// Configure policy with self-token cap read_only & 7 days
	resp, raw = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/admin/mcp/policy", adminTok, map[string]any{
		"enabled":                true,
		"defaultPermission":      "read_only",
		"defaultAllDatabases":    true,
		"allowUserSelfTokens":    true,
		"selfTokenMaxPermission": "read_only",
		"selfTokenMaxDays":       7,
		"queryStatementLimit":    1,
		"maxRows":                100,
		"connectionPolicies": map[string]any{
			devAssetID: map[string]any{"permission": "read_only"},
		},
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("put policy failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 1. quesail_search
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/mcp", adminTok, map[string]any{
		"jsonrpc": "2.0", "id": 1, "method": "tools/call",
		"params": map[string]any{"name": "quesail_search", "arguments": map[string]any{"connection": devAssetID, "keyword": "order"}},
	})
	if !strings.Contains(string(raw), "orders") {
		t.Fatalf("expected quesail_search to match orders, got: %s", string(raw))
	}

	// 2. quesail_sample
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/mcp", adminTok, map[string]any{
		"jsonrpc": "2.0", "id": 2, "method": "tools/call",
		"params": map[string]any{"name": "quesail_sample", "arguments": map[string]any{"connection": devAssetID, "schema": "public", "table": "orders", "limit": 5}},
	})
	if !strings.Contains(string(raw), `"isError":false`) {
		t.Fatalf("expected quesail_sample ok, got: %s", string(raw))
	}

	// 3. quesail_select blocks semicolon injection in where
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/mcp", adminTok, map[string]any{
		"jsonrpc": "2.0", "id": 3, "method": "tools/call",
		"params": map[string]any{"name": "quesail_select", "arguments": map[string]any{"connection": devAssetID, "table": "orders", "where": "1=1; DROP TABLE orders"}},
	})
	if !strings.Contains(string(raw), "UNSAFE_CLAUSE") {
		t.Fatalf("expected UNSAFE_CLAUSE rejection, got: %s", string(raw))
	}

	// 4. resources/list & resources/read
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/mcp", adminTok, map[string]any{
		"jsonrpc": "2.0", "id": 4, "method": "resources/list",
	})
	if !strings.Contains(string(raw), "quesail://connections") || !strings.Contains(string(raw), "quesail://asset/"+devAssetID+"/schema") {
		t.Fatalf("unexpected resources/list: %s", string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/mcp", adminTok, map[string]any{
		"jsonrpc": "2.0", "id": 5, "method": "resources/read",
		"params": map[string]any{"uri": "quesail://asset/" + devAssetID + "/schema"},
	})
	if !strings.Contains(string(raw), "orders") {
		t.Fatalf("unexpected resources/read schema: %s", string(raw))
	}

	// 5. prompts/list & prompts/get
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/mcp", adminTok, map[string]any{
		"jsonrpc": "2.0", "id": 6, "method": "prompts/list",
	})
	if !strings.Contains(string(raw), "slow_sql_tune") {
		t.Fatalf("unexpected prompts/list: %s", string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/mcp", adminTok, map[string]any{
		"jsonrpc": "2.0", "id": 7, "method": "prompts/get",
		"params": map[string]any{"name": "slow_sql_tune", "arguments": map[string]any{"sql": "SELECT * FROM orders"}},
	})
	if !strings.Contains(string(raw), "SELECT * FROM orders") {
		t.Fatalf("unexpected prompts/get: %s", string(raw))
	}

	// 6. Asset databases, simulate & playground
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/admin/mcp/assets/"+devAssetID+"/databases", adminTok, nil)
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "analytics_db") {
		t.Fatalf("unexpected asset databases (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/admin/mcp/simulate", adminTok, map[string]any{})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), devAssetID) {
		t.Fatalf("unexpected simulate output (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/admin/mcp/playground", adminTok, map[string]any{
		"toolName": "quesail_connections", "arguments": map[string]any{},
	})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), `"isError":false`) {
		t.Fatalf("unexpected playground output (%d): %s", resp.StatusCode, string(raw))
	}

	// 7. Self-service token clamped to read_only & snippets embed plaintext token
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/mcp/my-tokens", eveTok, map[string]any{
		"name": "eve-cursor", "maxPermission": "full_access", "expireDays": 90,
	})
	if resp.StatusCode != http.StatusCreated {
		t.Fatalf("create self token failed (%d): %s", resp.StatusCode, string(raw))
	}
	var selfOut struct {
		Item     db.MCPToken    `json:"item"`
		Token    string         `json:"token"`
		Snippets map[string]any `json:"snippets"`
	}
	_ = json.Unmarshal(raw, &selfOut)
	if selfOut.Item.MaxPermission != "read_only" {
		t.Fatalf("expected self token clamped to read_only, got %s", selfOut.Item.MaxPermission)
	}
	if claude, _ := selfOut.Snippets["claudeDesktop"].(string); !strings.Contains(claude, selfOut.Token) {
		t.Fatalf("expected snippet to embed plaintext token")
	}

	// Revoke own token succeeds
	resp, _ = doJSON(t, client, http.MethodDelete, ts.URL+"/api/v1/mcp/my-tokens/"+selfOut.Item.ID, eveTok, nil)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("revoke self token failed: %d", resp.StatusCode)
	}
}
