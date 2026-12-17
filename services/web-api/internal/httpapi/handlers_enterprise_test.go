package httpapi

import (
	"context"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"net/url"
	"strings"
	"testing"
	"time"

	"github.com/gorilla/websocket"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/edgeagent"
	"github.com/quesail/quesail/services/web-api/internal/notify"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestEnterpriseFivePillarsEndToEnd(t *testing.T) {
	mockW := &worker.MockClient{
		SchemaFn: func(_ context.Context, _ worker.SchemaParams) (worker.SchemaResult, error) {
			return worker.SchemaResult{
				Databases: []string{"appdb"},
				Schemas:   []string{"public"},
				Tables: []worker.SchemaTable{
					{
						Schema: "public",
						Name:   "users",
						Kind:   "table",
						Columns: []worker.SchemaColumn{
							{Name: "id", Type: "bigint", PrimaryKey: true},
							{Name: "customer_phone", Type: "varchar(32)"},
							{Name: "email", Type: "varchar(128)"},
						},
					},
				},
			}, nil
		},
		QueryFn: func(_ context.Context, p worker.QueryParams) (worker.QueryResult, error) {
			if strings.Contains(strings.ToUpper(p.SQL), "INFORMATION_SCHEMA") || strings.Contains(strings.ToUpper(p.SQL), "PG_CLASS") {
				return worker.QueryResult{
					Columns: []string{"rows", "data_bytes", "idx_bytes"},
					Rows:    [][]any{{int64(250000), int64(64 * 1024 * 1024), int64(12 * 1024 * 1024)}},
				}, nil
			}
			if strings.Contains(strings.ToUpper(p.SQL), "SELECT") {
				return worker.QueryResult{
					Columns: []string{"id", "customer_phone", "email"},
					Rows:    [][]any{{1, "13812345678", "alice@example.com"}},
				}, nil
			}
			return worker.QueryResult{AffectedRows: 1, ElapsedMs: 7}, nil
		},
	}

	ts, srv, st := setupSuiteServer(t, mockW)
	client := ts.Client()

	// 0. Bootstrap admin & create developer user + prod MySQL asset + prod PG asset.
	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "ent_admin", "displayName": "Ent Admin", "email": "admin@quesail.io", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	// Publish a simple 1-step workflow for ticket approvals
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workflows", boot.AccessToken, map[string]any{
		"tplName":   "Enterprise Test Flow",
		"isEnabled": true,
		"match":     map[string]any{"envTiers": []string{"prod", "dev"}},
		"graph": map[string]any{
			"nodes": []map[string]any{
				{"id": "n_start", "type": "start", "data": map[string]any{"label": "提交"}},
				{"id": "n_dba", "type": "approval", "data": map[string]any{"label": "DBA 审批", "approverRoles": []string{"super_admin"}}},
				{"id": "n_end", "type": "end", "data": map[string]any{"label": "完成"}},
			},
			"edges": []map[string]any{
				{"id": "e1", "source": "n_start", "target": "n_dba"},
				{"id": "e2", "source": "n_dba", "target": "n_end"},
			},
		},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create workflow failed (%d): %s", resp.StatusCode, string(raw))
	}
	var wfOut struct {
		Template db.WorkflowTemplate `json:"template"`
	}
	_ = json.Unmarshal(raw, &wfOut)
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workflows/"+wfOut.Template.ID+"/publish", boot.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("publish workflow failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Enable prod RequireTicket policy cleanly
	_, _ = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/env-policies", boot.AccessToken, map[string]any{
		"envTier":        "prod",
		"watermarkOn":    true,
		"requireTicket":  true,
		"allowDirectDdl": false,
		"exportRowCap":   5000,
	})

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"projectId": "proj-default", "assetName": "Prod PG", "assetKind": "database",
		"driverKey": "postgresql", "envTier": "prod", "host": "10.0.0.5", "port": 5432, "dbName": "appdb",
		"username": "postgres", "password": "pgsecret",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create prod pg asset failed (%d): %s", resp.StatusCode, string(raw))
	}
	var pgAssetOut struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &pgAssetOut)

	// Developer user with query + write capability (still blocked on prod unless break-glass/ticket)
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/roles", boot.AccessToken, map[string]any{
		"roleCode": "ent_dev", "roleName": "Enterprise Dev",
		"perms": map[string]any{
			"menus":        []string{"workbench", "tickets"},
			"capabilities": []string{"query:read", "query:write_direct", "ticket:submit_sql"},
		},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create role failed (%d): %s", resp.StatusCode, string(raw))
	}
	var roleOut struct {
		Role db.Role `json:"role"`
	}
	_ = json.Unmarshal(raw, &roleOut)
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
		"username": "alice_dev", "displayName": "Alice", "email": "alice@quesail.io",
		"password": "DevStrong!2026", "mustResetPw": false, "roleIds": []string{roleOut.Role.ID},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create dev user failed (%d): %s", resp.StatusCode, string(raw))
	}
	var devUserOut struct {
		User db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &devUserOut)
	_, _ = st.UpsertProjectMember(context.Background(), db.ProjectMember{
		ProjectID: "proj-default", UserID: devUserOut.User.ID,
	})
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
		"mode": "local", "username": "alice_dev", "password": "DevStrong!2026",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("login dev failed (%d): %s", resp.StatusCode, string(raw))
	}
	var devLogin struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &devLogin)

	// Allow ent_dev role to open break-glass
	resp, _ = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/break-glass/policy", boot.AccessToken, map[string]any{
		"enabled":                true,
		"maxDurationMinutes":     60,
		"defaultDurationMinutes": 30,
		"allowedRoleCodes":       []string{"super_admin", "dba", "ent_dev"},
		"requireMfaIfEnabled":    false,
		"allowProdWrite":         true,
		"allowProdDdl":           false,
		"allowUnmask":            true,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("save break-glass policy failed: %d", resp.StatusCode)
	}

	// -------- PILLAR 1: Sensitive Auto-Scan + Dynamic Masking Enforcement --------
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/sensitive/scan", boot.AccessToken, map[string]any{
		"assetId": pgAssetOut.Asset.ID, "database": "appdb", "sampleRows": 5,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("sensitive scan failed (%d): %s", resp.StatusCode, string(raw))
	}
	var scanOut struct {
		Found int `json:"found"`
	}
	_ = json.Unmarshal(raw, &scanOut)
	if scanOut.Found < 2 {
		t.Fatalf("expected at least 2 sensitive columns (phone + email), got %d (%s)", scanOut.Found, string(raw))
	}

	// Developer query must receive masked phone & email
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+pgAssetOut.Asset.ID+"/query", devLogin.AccessToken, map[string]any{
		"database": "appdb", "sql": "SELECT id, customer_phone, email FROM users;",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("dev masked query failed (%d): %s", resp.StatusCode, string(raw))
	}
	var qOut struct {
		Result        worker.QueryResult `json:"result"`
		MaskCount     int                `json:"maskCount"`
		MaskedColumns []string           `json:"maskedColumns"`
	}
	_ = json.Unmarshal(raw, &qOut)
	if qOut.MaskCount != 2 || len(qOut.MaskedColumns) != 2 || qOut.Result.Rows[0][1] != "138****5678" {
		t.Fatalf("expected masked query result, got maskCount=%d cols=%v row=%v", qOut.MaskCount, qOut.MaskedColumns, qOut.Result.Rows)
	}

	// -------- PILLAR 2: Break-Glass Emergency Write + Unmask + Revoke + Review --------
	// Prod write is blocked BEFORE Break-Glass
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+pgAssetOut.Asset.ID+"/query", devLogin.AccessToken, map[string]any{
		"database": "appdb", "sql": "UPDATE users SET email='x@y.com' WHERE id=1;",
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected prod write blocked (403) before break-glass, got %d", resp.StatusCode)
	}

	// Activate Break-Glass with write + unmask
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/break-glass/sessions", devLogin.AccessToken, map[string]any{
		"assetId":         pgAssetOut.Asset.ID,
		"databaseName":    "appdb",
		"scopes":          []string{"write", "unmask"},
		"durationMinutes": 15,
		"incidentRef":     "INC-9988",
		"reason":          "线上支付回调异常需要紧急订正单条记录并核验脱敏字段",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("activate break-glass failed (%d): %s", resp.StatusCode, string(raw))
	}
	var bgOut struct {
		Session db.BreakGlassSession `json:"session"`
	}
	_ = json.Unmarshal(raw, &bgOut)

	// Now SELECT returns UNMASKED values & UPDATE succeeds cleanly!
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+pgAssetOut.Asset.ID+"/query", devLogin.AccessToken, map[string]any{
		"database": "appdb", "sql": "SELECT id, customer_phone, email FROM users;",
	})
	_ = json.Unmarshal(raw, &qOut)
	if qOut.MaskCount != 0 || qOut.Result.Rows[0][1] != "13812345678" {
		t.Fatalf("expected break-glass unmask bypass, got maskCount=%d row=%v", qOut.MaskCount, qOut.Result.Rows)
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+pgAssetOut.Asset.ID+"/query", devLogin.AccessToken, map[string]any{
		"database": "appdb", "sql": "UPDATE users SET email='x@y.com' WHERE id=1;",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("expected prod write allowed during break-glass, got %d (%s)", resp.StatusCode, string(raw))
	}

	// Revoke & admin post-hoc audit + review
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/break-glass/sessions/"+bgOut.Session.ID+"/revoke", devLogin.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("revoke break-glass failed: %d", resp.StatusCode)
	}
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/break-glass/sessions/"+bgOut.Session.ID+"/audit", boot.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "UPDATE users") {
		t.Fatalf("expected break-glass window audit logs with UPDATE query (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/break-glass/sessions/"+bgOut.Session.ID+"/review", boot.AccessToken, map[string]any{
		"note": "已核对故障单 INC-9988 及 SQL 操作无误",
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"reviewState":"reviewed"`) {
		t.Fatalf("review break-glass failed (%d): %s", resp.StatusCode, string(raw))
	}

	// -------- PILLAR 3: Interactive IM Notification + Signed Callback Approval --------
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets", devLogin.AccessToken, map[string]any{
		"ticketKind": "ddl_change", "assetId": pgAssetOut.Asset.ID, "title": "IM 回调测试 DDL",
		"payload": map[string]any{"database": "appdb", "sql": "CREATE INDEX idx_email ON public.users (email);"},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("submit ticket failed (%d): %s", resp.StatusCode, string(raw))
	}
	var tktOut struct {
		Ticket db.Ticket `json:"ticket"`
	}
	_ = json.Unmarshal(raw, &tktOut)

	// Generate signed action token as the platform sends in IM cards
	approveTok := notify.SignActionToken(srv.callbackSecretKey(), tktOut.Ticket.ID, "approve", time.Hour)
	// GET confirm page must NOT mutate ticket state
	getConfirmResp, _ := client.Get(ts.URL + "/api/v1/callbacks/im/action?token=" + url.QueryEscape(approveTok))
	_ = getConfirmResp.Body.Close()
	if getConfirmResp.StatusCode != 200 {
		t.Fatalf("expected GET confirm page 200, got %d", getConfirmResp.StatusCode)
	}
	tktCheck, _ := st.GetTicketByID(context.Background(), tktOut.Ticket.ID)
	if tktCheck.TicketState != "pending" {
		t.Fatalf("GET confirm page must remain read-only, got state=%s", tktCheck.TicketState)
	}

	// Feishu interactive card JSON callback executes approval
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/callbacks/im/feishu", "", map[string]any{
		"action": map[string]any{
			"value": map[string]any{"callbackToken": approveTok},
		},
		"operator": map[string]any{"open_id": "ent_admin"},
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "interactive") {
		t.Fatalf("feishu card callback failed (%d): %s", resp.StatusCode, string(raw))
	}
	tktAfter, _ := st.GetTicketByID(context.Background(), tktOut.Ticket.ID)
	if tktAfter.TicketState != "approved" {
		t.Fatalf("expected ticket approved after Feishu callback, got %s", tktAfter.TicketState)
	}

	// -------- PILLAR 4: Online DDL Analyze & Start with Approved Ticket --------
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/online-ddl/analyze", devLogin.AccessToken, map[string]any{
		"assetId": pgAssetOut.Asset.ID, "database": "appdb",
		"sql": "CREATE INDEX idx_email ON public.users (email);",
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "CONCURRENTLY") {
		t.Fatalf("online ddl analyze failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Without ticketId on prod -> blocked 403
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/online-ddl/jobs", devLogin.AccessToken, map[string]any{
		"assetId": pgAssetOut.Asset.ID, "database": "appdb",
		"alterSql": "CREATE INDEX idx_email ON public.users (email);", "ddlTool": "native_online",
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected prod online ddl without ticket blocked (403), got %d", resp.StatusCode)
	}

	// With approved ticketId -> runs native_online cleanly
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/online-ddl/jobs", devLogin.AccessToken, map[string]any{
		"assetId": pgAssetOut.Asset.ID, "database": "appdb", "ticketId": tktOut.Ticket.ID,
		"alterSql": "CREATE INDEX idx_email ON public.users (email);", "ddlTool": "native_online",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("start online ddl job failed (%d): %s", resp.StatusCode, string(raw))
	}

	// -------- PILLAR 5: Wire Proxy Tokens & Live Intranet Edge Agent Tunnel Probe --------
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/wire-proxy/tokens", devLogin.AccessToken, map[string]any{
		"assetId": pgAssetOut.Asset.ID, "database": "appdb", "accessMode": "read", "expireHours": 4,
	})
	if resp.StatusCode != 201 || !strings.Contains(string(raw), "psql") {
		t.Fatalf("issue wire proxy token failed (%d): %s", resp.StatusCode, string(raw))
	}
	var wpOut struct {
		Token db.WireProxyToken `json:"token"`
	}
	_ = json.Unmarshal(raw, &wpOut)
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/wire-proxy/tokens/"+wpOut.Token.ID+"/revoke", devLogin.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("revoke proxy token failed: %d", resp.StatusCode)
	}

	// Edge Agent registration + live WS tunnel + probe
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/edge/agents", boot.AccessToken, map[string]any{
		"agentName": "vpc-prod-gateway", "zoneId": "zone-a", "remark": "Unit test gateway",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create edge agent failed (%d): %s", resp.StatusCode, string(raw))
	}
	var eaOut struct {
		Agent    db.EdgeAgent `json:"agent"`
		RawToken string       `json:"rawToken"`
	}
	_ = json.Unmarshal(raw, &eaOut)

	// Start target TCP echo server behind "intranet"
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("listen tcp: %v", err)
	}
	defer ln.Close()
	go func() {
		for {
			c, aErr := ln.Accept()
			if aErr != nil {
				return
			}
			go func(conn net.Conn) {
				defer conn.Close()
				_, _ = io.Copy(conn, conn)
			}(c)
		}
	}()
	tcpHost, tcpPortStr, _ := net.SplitHostPort(ln.Addr().String())
	var tcpPort int
	_, _ = fmt.Sscanf(tcpPortStr, "%d", &tcpPort)

	agentCtx, agentCancel := context.WithCancel(context.Background())
	defer agentCancel()
	wsURL := "ws" + strings.TrimPrefix(ts.URL, "http") + "/api/v1/edge/connect"
	agClient := &edgeagent.Client{ServerWSURL: wsURL, Token: eaOut.RawToken, ZoneID: "zone-a", AgentVer: "test"}
	go func() {
		_ = agClient.ConnectOnce(agentCtx)
	}()

	// Wait for agent online then probe through Edge Agent over HTTP API
	deadline := time.Now().Add(3 * time.Second)
	for time.Now().Before(deadline) {
		if srv.edgeHub != nil && srv.edgeHub.SnapshotByAgent()[eaOut.Agent.ID].Online {
			break
		}
		time.Sleep(25 * time.Millisecond)
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/edge/agents/"+eaOut.Agent.ID+"/probe", boot.AccessToken, map[string]any{
		"host": tcpHost, "port": tcpPort,
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"ok":true`) {
		t.Fatalf("edge agent probe failed (%d): %s", resp.StatusCode, string(raw))
	}
	_ = websocket.CloseNormalClosure
}

// Keep unused httptest import tidy if linter inspects
var _ = httptest.NewServer
