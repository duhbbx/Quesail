package httpapi

import (
	"bufio"
	"context"
	"encoding/json"
	"net/http"
	"strings"
	"testing"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/worker"
	"github.com/quesail/quesail/services/web-api/internal/workflow"
)

func TestPhaseAGovernanceLoopNotificationsDriftSoDAndExport(t *testing.T) {
	liveDDL := `CREATE TABLE "public"."orders" (
  "id" BIGINT NOT NULL PRIMARY KEY,
  "status" VARCHAR(32) NULL
);`
	mock := &worker.MockClient{
		TableDetailFn: func(_ context.Context, p worker.TableDetailParams) (worker.TableDetailResult, error) {
			return worker.TableDetailResult{
				Exists: true,
				DDL:    liveDDL,
			}, nil
		},
	}

	ts, st, _ := setupTestServerWithMock(t, mock)
	client := ts.Client()

	// Bootstrap admin1.
	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin1", "displayName": "Admin One", "email": "admin1@quesail.io", "password": "Admin1Pass#Strong",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string  `json:"accessToken"`
		User        db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &boot)

	// Create second approver (admin2 with dba role) & employee emp1 (developer role).
	dbaRole, _ := st.GetRoleByCode(context.Background(), "dba")
	devRole, _ := st.GetRoleByCode(context.Background(), "developer")
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
		"username": "admin2", "displayName": "DBA Approver", "email": "admin2@quesail.io",
		"password": "Admin2Pass#Strong", "mustResetPw": false, "roleIds": []string{dbaRole.ID},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create admin2 failed (%d): %s", resp.StatusCode, string(raw))
	}
	var admin2Created struct {
		User db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &admin2Created)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
		"mode": "local", "username": "admin2", "password": "Admin2Pass#Strong",
	})
	var admin2Tok struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &admin2Tok)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
		"username": "emp1", "displayName": "Emp Dev", "email": "emp1@quesail.io",
		"password": "EmpPass#Strong2026", "mustResetPw": false, "roleIds": []string{devRole.ID},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create emp1 failed (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
		"mode": "local", "username": "emp1", "password": "EmpPass#Strong2026",
	})
	var empTok struct {
		AccessToken string  `json:"accessToken"`
		User        db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &empTok)

	// Project & prod asset (enable forbidSelfApproval=true on prod env policy).
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/projects", boot.AccessToken, map[string]any{
		"projCode": "phasea", "projName": "Phase A Project",
	})
	var projOut struct {
		Project db.Project `json:"project"`
	}
	_ = json.Unmarshal(raw, &projOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"projectId": projOut.Project.ID, "assetName": "prod-pg", "assetKind": "database",
		"driverKey": "postgresql", "envTier": "prod", "host": "127.0.0.1", "port": 5432, "dbName": "app",
	})
	var assetOut struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &assetOut)

	// Grant emp1 read/write on prod-pg so impact preview & ticket submit succeed.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users/"+empTok.User.ID+"/grants", boot.AccessToken, map[string]any{
		"assetId": assetOut.Asset.ID, "databaseName": "app", "schemaName": "public", "accessMode": "read",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("grant emp1 failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Enable forbidSelfApproval=true on prod.
	resp, raw = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/env-policies", boot.AccessToken, map[string]any{
		"envTier": "prod", "watermarkOn": true, "requireTicket": true, "allowDirectDdl": false,
		"exportRowCap": 1000, "forbidSelfApproval": true,
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"forbidSelfApproval":true`) {
		t.Fatalf("update prod policy forbidSelfApproval failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Publish workflow assigned to admin1 only initially (tests transfer!).
	g := workflow.Graph{
		Nodes: []workflow.Node{
			{ID: "s", Type: "quesailNode", Data: workflow.NodeData{Kind: workflow.NodeStart}},
			{ID: "a", Type: "quesailNode", Data: workflow.NodeData{Kind: workflow.NodeApproval, Mode: workflow.ApprovalSingle, AssigneeUsers: []string{boot.User.ID}}},
			{ID: "e", Type: "quesailNode", Data: workflow.NodeData{Kind: workflow.NodeEnd}},
		},
		Edges: []workflow.Edge{
			{ID: "e1", Source: "s", Target: "a"},
			{ID: "e2", Source: "a", Target: "e"},
		},
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workflows", boot.AccessToken, map[string]any{
		"tplName": "Phase A Flow", "isEnabled": true, "graph": g,
	})
	var wf struct {
		Template db.WorkflowTemplate `json:"template"`
	}
	_ = json.Unmarshal(raw, &wf)
	_, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workflows/"+wf.Template.ID+"/publish", boot.AccessToken, map[string]any{})

	// Open SSE stream for emp1 to verify notification.new push.
	sseCtx, sseCancel := context.WithTimeout(context.Background(), 6*time.Second)
	defer sseCancel()
	sseReq, _ := http.NewRequestWithContext(sseCtx, http.MethodGet, ts.URL+"/api/v1/events/stream", nil)
	sseReq.Header.Set("Authorization", "Bearer "+empTok.AccessToken)
	sseResp, err := client.Do(sseReq)
	if err != nil || sseResp.StatusCode != 200 {
		t.Fatalf("emp1 SSE failed: %v", err)
	}
	defer sseResp.Body.Close()

	evCh := make(chan string, 32)
	go func() {
		sc := bufio.NewScanner(sseResp.Body)
		for sc.Scan() {
			ln := sc.Text()
			if strings.HasPrefix(ln, "event: ") {
				evCh <- strings.TrimPrefix(ln, "event: ")
			}
		}
	}()
	waitSSE := func(want string) {
		dl := time.After(3 * time.Second)
		for {
			select {
			case ev := <-evCh:
				if ev == want {
					return
				}
			case <-dl:
				t.Fatalf("timed out waiting for SSE %q", want)
			}
		}
	}
	waitSSE("notification.unread_count")

	// 1. Test SoD: admin1 submits a prod ticket, admin1 cannot approve it himself (400), must transfer to admin2.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets", boot.AccessToken, map[string]any{
		"ticketKind": "ddl_change", "projectId": projOut.Project.ID, "assetId": assetOut.Asset.ID,
		"title": "Admin Prod Self DDL", "workflowTplId": wf.Template.ID,
		"payload": map[string]any{"database": "app", "schema": "public", "sql": "ALTER TABLE public.orders ADD COLUMN tag VARCHAR(32);"},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("submit self ticket failed (%d): %s", resp.StatusCode, string(raw))
	}
	var selfTkt struct {
		Ticket db.Ticket `json:"ticket"`
	}
	_ = json.Unmarshal(raw, &selfTkt)

	// admin1 self-approve blocked by SoD.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+selfTkt.Ticket.ID+"/approve", boot.AccessToken, map[string]any{
		"decision": "approve", "remark": "self try",
	})
	if resp.StatusCode != 400 || !strings.Contains(string(raw), "禁止自审") {
		t.Fatalf("expected SoD self-approve block, got %d: %s", resp.StatusCode, string(raw))
	}

	// List approvers for transfer modal.
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/tickets/approvers", boot.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), admin2Created.User.ID) {
		t.Fatalf("expected admin2 in /tickets/approvers, got %d: %s", resp.StatusCode, string(raw))
	}

	// Transfer to admin2 -> admin2 pending count increases.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+selfTkt.Ticket.ID+"/approve", boot.AccessToken, map[string]any{
		"decision": "transfer", "targetUserId": admin2Created.User.ID, "remark": "请DBA代审",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("transfer failed (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/tickets/pending-count", admin2Tok.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"pendingCount":1`) {
		t.Fatalf("expected admin2 pendingCount=1 after transfer, got %d: %s", resp.StatusCode, string(raw))
	}

	// admin1 withdraws (cancels) the ticket.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+selfTkt.Ticket.ID+"/cancel", boot.AccessToken, map[string]any{
		"remark": "改期处理",
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"ticketState":"cancelled"`) {
		t.Fatalf("cancel failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 2. emp1 submits DDL ticket -> comment -> reject -> emp1 gets notification -> resubmit with parentTicketId -> admin2 approves -> Pre-Execute Drift Check blocks on DDL change -> forceOnDrift succeeds.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets", empTok.AccessToken, map[string]any{
		"ticketKind": "ddl_change", "projectId": projOut.Project.ID, "assetId": assetOut.Asset.ID,
		"title": "订单加字段 v1", "workflowTplId": wf.Template.ID,
		"payload": map[string]any{"database": "app", "schema": "public", "sql": "ALTER TABLE public.orders ADD COLUMN remark VARCHAR(64);"},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("emp1 submit failed (%d): %s", resp.StatusCode, string(raw))
	}
	var empTkt1 struct {
		Ticket db.Ticket `json:"ticket"`
	}
	_ = json.Unmarshal(raw, &empTkt1)

	// Comment from admin1 & reply from emp1.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+empTkt1.Ticket.ID+"/comments", boot.AccessToken, map[string]any{
		"remark": "请补充字段长度依据",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("comment failed (%d): %s", resp.StatusCode, string(raw))
	}
	waitSSE("notification.new")

	// Reject -> unified notification created.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+empTkt1.Ticket.ID+"/approve", boot.AccessToken, map[string]any{
		"decision": "reject", "remark": "长度需改为128",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("reject failed (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/notifications", empTok.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "ticket_rejected") || !strings.Contains(string(raw), "ticket_comment") {
		t.Fatalf("expected unified notifications for comment & rejection, got %d: %s", resp.StatusCode, string(raw))
	}

	// Mark all notifications read.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/notifications/read", empTok.AccessToken, map[string]any{"all": true})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"unreadCount":0`) {
		t.Fatalf("mark notifications read failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Resubmit revised ticket referencing parentTicketId -> revisionNo=2 & parent rejected ack cleared.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets", empTok.AccessToken, map[string]any{
		"ticketKind": "ddl_change", "projectId": projOut.Project.ID, "assetId": assetOut.Asset.ID,
		"title": "订单加字段 v2", "workflowTplId": wf.Template.ID,
		"payload": map[string]any{
			"database": "app", "schema": "public",
			"sql":            "ALTER TABLE public.orders ADD COLUMN remark VARCHAR(128);",
			"parentTicketId": empTkt1.Ticket.ID,
		},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("resubmit v2 failed (%d): %s", resp.StatusCode, string(raw))
	}
	var empTkt2 struct {
		Ticket db.Ticket `json:"ticket"`
	}
	_ = json.Unmarshal(raw, &empTkt2)
	if !strings.Contains(string(empTkt2.Ticket.PayloadJSON), `"revisionNo":2`) || !strings.Contains(string(empTkt2.Ticket.PayloadJSON), empTkt1.Ticket.TicketNo) {
		t.Fatalf("expected revisionNo=2 and parentTicketNo in v2 payload, got %s", string(empTkt2.Ticket.PayloadJSON))
	}

	// Approve v2.
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+empTkt2.Ticket.ID+"/approve", boot.AccessToken, map[string]any{
		"decision": "approve", "remark": "LGTM",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("approve v2 failed (%d)", resp.StatusCode)
	}

	// Simulate live schema drift on public.orders before execution!
	liveDDL = `CREATE TABLE "public"."orders" (
  "id" BIGINT NOT NULL PRIMARY KEY,
  "status" VARCHAR(32) NULL,
  "concurrent_col" INT NULL
);`
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/tickets/"+empTkt2.Ticket.ID+"/pre-execute-check", boot.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"hasDrift":true`) {
		t.Fatalf("expected pre-execute-check hasDrift=true, got %d: %s", resp.StatusCode, string(raw))
	}

	// Normal execute MUST be blocked with 409 object_drift_detected.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+empTkt2.Ticket.ID+"/execute", boot.AccessToken, map[string]any{})
	if resp.StatusCode != 409 || !strings.Contains(string(raw), "object_drift_detected") {
		t.Fatalf("expected 409 object_drift_detected on execute, got %d: %s", resp.StatusCode, string(raw))
	}

	// Force execute succeeds.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+empTkt2.Ticket.ID+"/execute", boot.AccessToken, map[string]any{"forceOnDrift": true})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"ticketState":"succeeded"`) {
		t.Fatalf("expected forceOnDrift execute to succeed, got %d: %s", resp.StatusCode, string(raw))
	}

	// 3. Audit log export & ticket ledger export (CSV & JSON).
	dlResp, dlRaw := doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/audit/logs/export?format=csv", boot.AccessToken, nil)
	if dlResp.StatusCode != 200 || !strings.Contains(dlResp.Header.Get("Content-Disposition"), "quesail-audit-logs.csv") || !strings.Contains(string(dlRaw), "approve_transfer") {
		t.Fatalf("unexpected audit CSV export (%d): %s", dlResp.StatusCode, string(dlRaw))
	}
	dlResp, dlRaw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/tickets/export?format=json", empTok.AccessToken, nil)
	if dlResp.StatusCode != 200 || !strings.Contains(dlResp.Header.Get("Content-Disposition"), "quesail-tickets-ledger.json") || !strings.Contains(string(dlRaw), empTkt2.Ticket.TicketNo) {
		t.Fatalf("unexpected tickets JSON export (%d): %s", dlResp.StatusCode, string(dlRaw))
	}
}
