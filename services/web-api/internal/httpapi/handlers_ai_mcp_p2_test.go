package httpapi

import (
	"bytes"
	"context"
	"encoding/json"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestAIP2GlossaryRAGInlineEditTicketPrecheckAndAgentStream(t *testing.T) {
	var round atomic.Int32
	mockLLM := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		n := round.Add(1)
		w.Header().Set("Content-Type", "application/json")
		if n == 1 {
			_ = json.NewEncoder(w).Encode(map[string]any{
				"choices": []map[string]any{{
					"message": map[string]any{
						"role":    "assistant",
						"content": "正在检索订单表并生成变更建议。",
						"tool_calls": []map[string]any{
							{
								"id":   "call_1",
								"type": "function",
								"function": map[string]any{
									"name":      "quesail_search",
									"arguments": `{"keyword":"orders"}`,
								},
							},
							{
								"id":   "call_2",
								"type": "function",
								"function": map[string]any{
									"name":      "propose_sql_change",
									"arguments": `{"title":"清理测试脏数据","sql":"DELETE FROM orders WHERE status = 'cancelled';","reason":"清理取消订单"}`,
								},
							},
						},
					},
				}},
			})
			return
		}
		_ = json.NewEncoder(w).Encode(map[string]any{
			"choices": []map[string]any{{
				"message": map[string]any{
					"role":    "assistant",
					"content": "已完成探查，请审核上方变更确认卡片。",
				},
			}},
		})
	}))
	defer mockLLM.Close()

	mockW := &worker.MockClient{
		SchemaFn: func(_ context.Context, _ worker.SchemaParams) (worker.SchemaResult, error) {
			return worker.SchemaResult{
				Databases: []string{"app_db"},
				Tables: []worker.SchemaTable{
					{Schema: "public", Name: "orders", Columns: []worker.SchemaColumn{{Name: "id", Type: "bigint"}, {Name: "status", Type: "text"}}},
				},
			}, nil
		},
	}
	ts, st, _ := setupTestServerWithMock(t, mockW)
	adminTok, devAssetID, _ := bootstrapAndCreateTwoAssets(t, ts, false, "dev")
	client := ts.Client()

	// 1. Glossary CRUD + MCP resource quesail://glossary
	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/glossary", adminTok, map[string]any{
		"term":       "GMV",
		"aliases":    "成交总额,有效订单金额",
		"category":   "metric",
		"definition": "已支付且未退款订单总金额",
		"sqlSnippet": "SELECT SUM(amount) FROM orders WHERE status = 'paid'",
		"tags":       "orders,kpi",
		"enabled":    true,
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("create glossary failed (%d): %s", resp.StatusCode, string(raw))
	}
	var gOut struct {
		Item db.AIGlossaryEntry `json:"item"`
	}
	_ = json.Unmarshal(raw, &gOut)
	if gOut.Item.ID == "" {
		t.Fatalf("expected glossary item id: %s", string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/ai/glossary", adminTok, nil)
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "GMV") {
		t.Fatalf("list glossary failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Verify MCP resource quesail://glossary returns the entry
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/mcp", adminTok, map[string]any{
		"jsonrpc": "2.0", "id": 1, "method": "resources/read",
		"params": map[string]any{"uri": "quesail://glossary"},
	})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "GMV") {
		t.Fatalf("mcp glossary resource failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 2. Chat auto-RAG injection reflects ragMatches >= 1
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/chat", adminTok, map[string]any{
		"assetId": devAssetID, "mode": "chat", "prompt": "帮我写一条统计本月 GMV 的 SQL", "autoFetchContext": false,
	})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), `"ragMatches":1`) {
		t.Fatalf("expected ragMatches=1 in ai chat (%d): %s", resp.StatusCode, string(raw))
	}

	// 3. Inline SQL rewrite (builtin optimize adds LIMIT + glossary match)
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/inline-edit", adminTok, map[string]any{
		"assetId": devAssetID, "action": "optimize", "selectedSql": "SELECT * FROM orders",
		"instruction": "统计 GMV 并限制返回行数",
	})
	if resp.StatusCode != http.StatusOK || (!strings.Contains(string(raw), "LIMIT") && !strings.Contains(string(raw), "FETCH FIRST")) {
		t.Fatalf("expected inline-edit optimize to add row limit clause (%d): %s", resp.StatusCode, string(raw))
	}

	// 4. Ticket AI Pre-Check
	payload, _ := json.Marshal(map[string]any{
		"database": "app_db",
		"sql":      "DROP TABLE orders;",
		"impact":   map[string]any{"totalAffectedRows": 25000},
	})
	tk, err := st.CreateTicket(context.Background(), db.Ticket{
		TicketNo:    "TKT-P2-001",
		TicketKind:  "ddl_change",
		AssetID:     devAssetID,
		EnvTier:     "prod",
		ApplicantID: "admin-test",
		TicketState: "pending",
		RiskLevel:   "high",
		Title:       "删除历史订单表",
		PayloadJSON: payload,
	})
	if err != nil {
		t.Fatalf("create ticket failed: %v", err)
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+tk.ID+"/ai-precheck", adminTok, nil)
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), `"riskLevel":"high"`) {
		t.Fatalf("expected high risk precheck (%d): %s", resp.StatusCode, string(raw))
	}

	// 5. AI Agent multi-round SSE stream with mock OpenAI tool_calls
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/models", adminTok, map[string]any{
		"name": "Mock Agent LLM", "apiStyle": "chat_completions", "baseUrl": mockLLM.URL,
		"model": "mock-gpt", "enabled": true, "isDefault": true, "apiKey": "sk-test",
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("save mock model failed (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/ai/policy", adminTok, map[string]any{
		"enabled": true, "allowedEnvTiers": []string{"dev"},
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("put ai policy failed (%d): %s", resp.StatusCode, string(raw))
	}

	agentBody, _ := json.Marshal(map[string]any{
		"assetId": devAssetID, "prompt": "检查 orders 表并提议清理已取消订单",
	})
	req, _ := http.NewRequest(http.MethodPost, ts.URL+"/api/v1/ai/agent/stream", bytes.NewReader(agentBody))
	req.Header.Set("Authorization", "Bearer "+adminTok)
	req.Header.Set("Content-Type", "application/json")
	streamResp, err := client.Do(req)
	if err != nil {
		t.Fatalf("agent stream request failed: %v", err)
	}
	defer streamResp.Body.Close()
	sseRaw, _ := io.ReadAll(streamResp.Body)
	sseStr := string(sseRaw)
	if streamResp.StatusCode != http.StatusOK {
		t.Fatalf("agent stream status %d: %s", streamResp.StatusCode, sseStr)
	}
	for _, want := range []string{"event: step", "event: proposal", "event: done", "quesail_search", "已完成探查"} {
		if !strings.Contains(sseStr, want) {
			t.Fatalf("expected %q in agent SSE stream, got:\n%s", want, sseStr)
		}
	}

	// Delete glossary entry
	resp, raw = doJSON(t, client, http.MethodDelete, ts.URL+"/api/v1/ai/glossary/"+gOut.Item.ID, adminTok, nil)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("delete glossary failed (%d): %s", resp.StatusCode, string(raw))
	}
}

func TestMCPP2MultimodalPaginationCIDRRateLimitRotateAndAlert(t *testing.T) {
	var alertHits atomic.Int32
	webhookSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		alertHits.Add(1)
		w.WriteHeader(http.StatusOK)
	}))
	defer webhookSrv.Close()

	mockW := &worker.MockClient{
		QueryFn: func(_ context.Context, p worker.QueryParams) (worker.QueryResult, error) {
			if strings.Contains(p.SQL, `"find"`) {
				return worker.QueryResult{
					Columns: []string{"_id", "name"},
					Rows:    [][]any{{"m1", "doc1"}, {"m2", "doc2"}},
				}, nil
			}
			return worker.QueryResult{
				Columns: []string{"id"},
				Rows:    [][]any{{1}, {2}, {3}, {4}, {5}},
			}, nil
		},
	}
	ts, st, _ := setupTestServerWithMock(t, mockW)
	adminTok, devAssetID, _ := bootstrapAndCreateTwoAssets(t, ts, false, "dev")
	client := ts.Client()

	// Create notification channel for IM alert test
	ch, err := st.UpsertNotificationChannel(context.Background(), db.NotificationChannel{
		ChannelName: "MCP Alert Hook",
		ChannelType: "webhook",
		WebhookURL:  webhookSrv.URL,
		Enabled:     true,
	})
	if err != nil {
		t.Fatalf("create notification channel failed: %v", err)
	}
	resp, raw := doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/admin/mcp/policy", adminTok, map[string]any{
		"enabled":                true,
		"defaultPermission":      "read_only",
		"defaultAllDatabases":    true,
		"queryStatementLimit":    1,
		"maxRows":                200,
		"alertChannelId":         ch.ID,
		"alertOnDenied":          true,
		"alertOnProdPropose":     true,
		"connectionPolicies":     map[string]any{},
		"disabledTools":          []string{},
		"allowUserSelfTokens":    true,
		"selfTokenMaxPermission": "read_only",
		"selfTokenMaxDays":       30,
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("update mcp policy failed (%d): %s", resp.StatusCode, string(raw))
	}

	callTool := func(tok, name string, args map[string]any) (int, string) {
		r, b := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/mcp", tok, map[string]any{
			"jsonrpc": "2.0", "id": 1, "method": "tools/call",
			"params": map[string]any{"name": name, "arguments": args},
		})
		return r.StatusCode, string(b)
	}

	// 1. Open & close read-only session
	code, body := callTool(adminTok, "quesail_open_session", map[string]any{"connection": devAssetID, "database": "app_db"})
	if code != http.StatusOK || !strings.Contains(body, "sessionId") {
		t.Fatalf("open session failed (%d): %s", code, body)
	}
	code, body = callTool(adminTok, "quesail_close_session", map[string]any{"sessionId": "nonexistent"})
	if code != http.StatusOK {
		t.Fatalf("close session failed (%d): %s", code, body)
	}

	// 2. Mongo find + aggregate write-stage block
	code, body = callTool(adminTok, "quesail_mongo_find", map[string]any{"connection": devAssetID, "collection": "events", "limit": 5})
	if code != http.StatusOK || !strings.Contains(body, "doc1") {
		t.Fatalf("mongo find failed (%d): %s", code, body)
	}
	code, body = callTool(adminTok, "quesail_mongo_aggregate", map[string]any{"connection": devAssetID, "collection": "events", "pipeline": `[{"$out":"hacked"}]`})
	if code != http.StatusOK || !strings.Contains(body, "MONGO_WRITE_STAGE_BLOCKED") {
		t.Fatalf("expected mongo $out block (%d): %s", code, body)
	}

	// 3. quesail_query cursor pagination (5 rows, pageSize=2 -> 3 pages)
	code, body = callTool(adminTok, "quesail_query", map[string]any{"connection": devAssetID, "sql": "SELECT id FROM t", "pageSize": 2})
	if code != http.StatusOK || !strings.Contains(body, `"hasMore":true`) || !strings.Contains(body, "cur_") {
		t.Fatalf("expected paginated page 1 with nextCursor (%d): %s", code, body)
	}
	var rpcOut struct {
		Result struct {
			StructuredContent struct {
				NextCursor string `json:"nextCursor"`
				HasMore    bool   `json:"hasMore"`
				RowCount   int    `json:"rowCount"`
			} `json:"structuredContent"`
		} `json:"result"`
	}
	_ = json.Unmarshal([]byte(body), &rpcOut)
	cur := rpcOut.Result.StructuredContent.NextCursor
	if cur == "" {
		t.Fatalf("missing nextCursor in response: %s", body)
	}
	code, body = callTool(adminTok, "quesail_query", map[string]any{"connection": devAssetID, "cursor": cur, "pageSize": 2})
	if code != http.StatusOK || !strings.Contains(body, `"hasMore":true`) {
		t.Fatalf("expected page 2 hasMore=true (%d): %s", code, body)
	}
	code, body = callTool(adminTok, "quesail_query", map[string]any{"connection": devAssetID, "cursor": cur, "pageSize": 2})
	if code != http.StatusOK || !strings.Contains(body, `"hasMore":false`) {
		t.Fatalf("expected page 3 hasMore=false (%d): %s", code, body)
	}

	// 4. IM alert triggered on denied write query
	code, body = callTool(adminTok, "quesail_query", map[string]any{"connection": devAssetID, "sql": "DELETE FROM users"})
	if code != http.StatusOK || !strings.Contains(body, "READ_ONLY_QUERY") {
		t.Fatalf("expected READ_ONLY_QUERY denial (%d): %s", code, body)
	}
	deadline := time.Now().Add(2 * time.Second)
	for alertHits.Load() == 0 && time.Now().Before(deadline) {
		time.Sleep(25 * time.Millisecond)
	}
	if alertHits.Load() == 0 {
		t.Fatalf("expected IM alert webhook to fire on denied MCP call")
	}

	// 5. CIDR allowlist 403
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/admin/mcp/tokens", adminTok, map[string]any{
		"name": "CIDR Blocked", "maxPermission": "read_only", "allowedCidrs": []string{"10.0.0.0/8"},
	})
	if resp.StatusCode != http.StatusOK && resp.StatusCode != http.StatusCreated {
		t.Fatalf("create cidr token failed (%d): %s", resp.StatusCode, string(raw))
	}
	var tokOut struct {
		Token string `json:"token"`
		Item  struct {
			ID string `json:"id"`
		} `json:"item"`
	}
	_ = json.Unmarshal(raw, &tokOut)
	code, _ = callTool(tokOut.Token, "quesail_search", map[string]any{"connection": devAssetID})
	if code != http.StatusForbidden {
		t.Fatalf("expected 403 for CIDR-blocked token, got %d", code)
	}

	// 6. Rate limit 429 & atomic rotate (old 401, new 200)
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/admin/mcp/tokens", adminTok, map[string]any{
		"name": "RPM Token", "maxPermission": "read_only", "allowedCidrs": []string{"127.0.0.1/32"}, "rateLimitRpm": 2,
	})
	if resp.StatusCode != http.StatusOK && resp.StatusCode != http.StatusCreated {
		t.Fatalf("create rpm token failed (%d): %s", resp.StatusCode, string(raw))
	}
	_ = json.Unmarshal(raw, &tokOut)
	oldTok := tokOut.Token
	tokID := tokOut.Item.ID

	if c, _ := callTool(oldTok, "quesail_search", map[string]any{"connection": devAssetID}); c != http.StatusOK {
		t.Fatalf("expected 1st RPM call 200, got %d", c)
	}
	if c, _ := callTool(oldTok, "quesail_search", map[string]any{"connection": devAssetID}); c != http.StatusOK {
		t.Fatalf("expected 2nd RPM call 200, got %d", c)
	}
	if c, _ := callTool(oldTok, "quesail_search", map[string]any{"connection": devAssetID}); c != http.StatusTooManyRequests {
		t.Fatalf("expected 3rd RPM call 429, got %d", c)
	}

	// Rotate token -> old 401, new 200 (after creating a fresh non-rate-limited token to keep test deterministic)
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/admin/mcp/tokens/"+tokID+"/rotate", adminTok, nil)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("rotate token failed (%d): %s", resp.StatusCode, string(raw))
	}
	var rotOut struct {
		Token string `json:"token"`
	}
	_ = json.Unmarshal(raw, &rotOut)
	if rotOut.Token == "" || rotOut.Token == oldTok {
		t.Fatalf("expected new rotated token, got %q", rotOut.Token)
	}
	if c, _ := callTool(oldTok, "quesail_search", map[string]any{"connection": devAssetID}); c != http.StatusUnauthorized {
		t.Fatalf("expected 401 for old rotated token, got %d", c)
	}
	// Reset rate-limit bucket for tokID to assert new secret authenticates 200 cleanly
	mcpTokenRateLimiter.Lock()
	delete(mcpTokenRateLimiter.buckets, tokID)
	mcpTokenRateLimiter.Unlock()
	if c, _ := callTool(rotOut.Token, "quesail_search", map[string]any{"connection": devAssetID}); c != http.StatusOK {
		t.Fatalf("expected 200 for new rotated token, got %d", c)
	}
}
