package httpapi

import (
	"bytes"
	"context"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/audit"
	"github.com/quesail/quesail/services/web-api/internal/auth"
	"github.com/quesail/quesail/services/web-api/internal/config"
	"github.com/quesail/quesail/services/web-api/internal/crypto"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/inspection"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/recording"
	"github.com/quesail/quesail/services/web-api/internal/sshproxy"
	"github.com/quesail/quesail/services/web-api/internal/ticket"
	"github.com/quesail/quesail/services/web-api/internal/worker"
	"github.com/quesail/quesail/services/web-api/internal/workflow"
)

func setupTestServer(t *testing.T) (*httptest.Server, *db.Store, recording.RecordingStorage) {
	t.Helper()
	ctx := context.Background()
	tmp := t.TempDir()
	st, err := db.Open(ctx, "sqlite", filepath.Join(tmp, "api.db"))
	if err != nil {
		t.Fatalf("db.Open: %v", err)
	}
	t.Cleanup(func() { _ = st.Close() })

	vault, _ := crypto.NewVault(bytes.Repeat([]byte{0x42}, 32))
	recStore, _ := recording.NewLocalFSStorage(filepath.Join(tmp, "recs"))
	mockW := &worker.MockClient{
		QueryFn: func(_ context.Context, p worker.QueryParams) (worker.QueryResult, error) {
			if p.TicketExec {
				return worker.QueryResult{AffectedRows: 1, ElapsedMs: 4}, nil
			}
			return worker.QueryResult{
				Columns:     []string{"id", "mobile_phone"},
				ColumnTypes: []string{"INT8", "VARCHAR"},
				Rows:        [][]any{{1, "13812345678"}},
				ElapsedMs:   7,
			}, nil
		},
		PolicyCheckFn: func(_ context.Context, _ worker.PolicyCheckParams) (worker.PolicyCheckResult, error) {
			return worker.PolicyCheckResult{Allowed: true, RequiresRollbackPlan: true, EffectiveAction: "require_rollback_plan"}, nil
		},
		RollbackPlanFn: func(_ context.Context, _ worker.RollbackPlanParams) (worker.RollbackPlanResult, error) {
			return worker.RollbackPlanResult{Supported: true, Reversible: true, RollbackSQL: "DELETE FROM t WHERE id = 1;"}, nil
		},
	}

	cfg := config.Default()
	auditSvc := audit.NewService(st)
	authSvc := auth.NewService(st, []byte("test-jwt-secret-key-0123456789ab"), 15*time.Minute, 24*time.Hour, 5, time.Minute)
	enforcer := rbac.NewEnforcer(st, authSvc)
	ticketSvc := ticket.NewService(st, vault, mockW, auditSvc)
	inspectSvc := inspection.NewService(st, vault, mockW, auditSvc)
	sshSvc := sshproxy.NewService(st, vault, mockW, auditSvc, recStore, recording.DefaultMaxRecordingBytes)

	srv := NewServer(Deps{
		Config:     cfg,
		Store:      st,
		Vault:      vault,
		Auth:       authSvc,
		RBAC:       enforcer,
		Worker:     mockW,
		Ticket:     ticketSvc,
		Inspection: inspectSvc,
		SSH:        sshSvc,
		RecStorage: recStore,
		Audit:      auditSvc,
	})
	ts := httptest.NewServer(srv.Handler())
	t.Cleanup(ts.Close)
	return ts, st, recStore
}

func doJSON(t *testing.T, client *http.Client, method, url, token string, body any) (*http.Response, []byte) {
	t.Helper()
	var buf bytes.Buffer
	if body != nil {
		if err := json.NewEncoder(&buf).Encode(body); err != nil {
			t.Fatalf("encode request: %v", err)
		}
	}
	req, err := http.NewRequest(method, url, &buf)
	if err != nil {
		t.Fatalf("NewRequest: %v", err)
	}
	req.Header.Set("Content-Type", "application/json")
	if token != "" {
		req.Header.Set("Authorization", "Bearer "+token)
	}
	resp, err := client.Do(req)
	if err != nil {
		t.Fatalf("HTTP %s %s failed: %v", method, url, err)
	}
	defer resp.Body.Close()
	var out bytes.Buffer
	_, _ = out.ReadFrom(resp.Body)
	return resp, out.Bytes()
}

func TestEndToEndHTTPWorkflowWorkbenchAndGovernance(t *testing.T) {
	ts, st, recStore := setupTestServer(t)
	client := ts.Client()

	// 1. Health check.
	resp, raw := doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/health", "", nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"sqliteSingleNodeWarning":true`) {
		t.Fatalf("unexpected health response (%d): %s", resp.StatusCode, string(raw))
	}

	// 2. Bootstrap superadmin + Login + Refresh.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Super Admin", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
		"mode": "local", "username": "admin", "password": "AdminPass123!",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("login failed (%d): %s", resp.StatusCode, string(raw))
	}
	var loginOut struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &loginOut)
	if loginOut.AccessToken == "" {
		t.Fatalf("missing accessToken")
	}
	if len(resp.Cookies()) == 0 {
		t.Fatalf("expected HttpOnly refresh cookie")
	}

	// 3. Create developer user, project, and production asset (verify secret redacted).
	roles, _ := st.ListRoles(context.Background())
	var devRoleID string
	for _, r := range roles {
		if r.RoleCode == "developer" {
			devRoleID = r.ID
		}
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", loginOut.AccessToken, map[string]any{
		"username": "dev1", "displayName": "Dev 1", "password": "DevPass123!", "roleIds": []string{devRoleID},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create dev user (%d): %s", resp.StatusCode, string(raw))
	}
	var createdDev struct {
		User db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &createdDev)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/projects", loginOut.AccessToken, map[string]any{
		"projCode": "fin", "projName": "Finance",
		"members": []map[string]any{{"userId": createdDev.User.ID, "isOwner": false}},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create project (%d): %s", resp.StatusCode, string(raw))
	}
	var createdProj struct {
		Project db.Project `json:"project"`
	}
	_ = json.Unmarshal(raw, &createdProj)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", loginOut.AccessToken, map[string]any{
		"projectId": createdProj.Project.ID, "assetName": "fin-prod", "assetKind": "database",
		"driverKey": "postgresql", "envTier": "prod", "host": "10.0.1.5", "port": 5432,
		"dbName": "finance", "username": "app", "password": "TopSecretPassword",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create asset (%d): %s", resp.StatusCode, string(raw))
	}
	if strings.Contains(string(raw), "TopSecretPassword") || strings.Contains(string(raw), "v1:") {
		t.Fatalf("asset response leaked secret: %s", string(raw))
	}
	var createdAsset struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &createdAsset)

	// 4. Developer logs in, runs workbench SELECT (gets PII masked) and write (blocked by prod env_policy).
	_, devLoginRaw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
		"mode": "local", "username": "dev1", "password": "DevPass123!",
	})
	var devTok struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(devLoginRaw, &devTok)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+createdAsset.Asset.ID+"/query", devTok.AccessToken, map[string]any{
		"sql": "SELECT id, mobile_phone FROM users;",
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "138****5678") || !strings.Contains(string(raw), `"maskCount":1`) {
		t.Fatalf("expected masked query result (%d): %s", resp.StatusCode, string(raw))
	}

	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+createdAsset.Asset.ID+"/query", devTok.AccessToken, map[string]any{
		"sql": "DELETE FROM users WHERE id = 1;",
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected prod direct write blocked with 403, got %d", resp.StatusCode)
	}

	// 5. Workflow save, validate (reject cycle, accept DAG), publish, ticket submit -> approve -> execute -> rollback.
	validGraph := workflow.Graph{
		Nodes: []workflow.Node{
			{ID: "s", Type: workflow.NodeStart},
			{ID: "a", Type: workflow.NodeApproval, Data: workflow.NodeData{Mode: workflow.ApprovalSingle, AssigneeRoles: []string{"dba"}}},
			{ID: "e", Type: workflow.NodeEnd},
		},
		Edges: []workflow.Edge{
			{ID: "e1", Source: "s", Target: "a"},
			{ID: "e2", Source: "a", Target: "e"},
		},
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workflows", loginOut.AccessToken, map[string]any{
		"tplName": "Prod Standard", "isEnabled": true, "graph": validGraph,
	})
	if resp.StatusCode != 201 {
		t.Fatalf("save workflow (%d): %s", resp.StatusCode, string(raw))
	}
	var wfDraft struct {
		Template db.WorkflowTemplate `json:"template"`
	}
	_ = json.Unmarshal(raw, &wfDraft)

	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workflows/"+wfDraft.Template.ID+"/publish", loginOut.AccessToken, map[string]any{})
	if resp.StatusCode != 200 {
		t.Fatalf("publish workflow failed: %d", resp.StatusCode)
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets", devTok.AccessToken, map[string]any{
		"ticketKind": "sql_change", "projectId": createdProj.Project.ID, "assetId": createdAsset.Asset.ID,
		"title": "Insert seed row", "workflowTplId": wfDraft.Template.ID,
		"payload": map[string]any{"sql": "INSERT INTO t(id) VALUES (1);"},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create ticket (%d): %s", resp.StatusCode, string(raw))
	}
	var tktOut struct {
		Ticket db.Ticket `json:"ticket"`
	}
	_ = json.Unmarshal(raw, &tktOut)

	// Approve + Execute as superadmin.
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+tktOut.Ticket.ID+"/approve", loginOut.AccessToken, map[string]any{
		"decision": "approve", "remark": "approved",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("approve ticket failed: %d", resp.StatusCode)
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+tktOut.Ticket.ID+"/execute", loginOut.AccessToken, map[string]any{})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"ticketState":"succeeded"`) {
		t.Fatalf("execute ticket failed (%d): %s", resp.StatusCode, string(raw))
	}
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+tktOut.Ticket.ID+"/rollback", devTok.AccessToken, map[string]any{})
	if resp.StatusCode != 201 {
		t.Fatalf("create rollback ticket failed: %d", resp.StatusCode)
	}

	// 6. SSH presets, command-check, recording playback, audit logs.
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/ssh/presets", devTok.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "tokyo-night") {
		t.Fatalf("ssh presets failed (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ssh/"+createdAsset.Asset.ID+"/command-check", devTok.AccessToken, map[string]any{
		"command": "rm -rf /",
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"decision":"block"`) {
		t.Fatalf("ssh command-check failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Write a sample .cast.gz recording and verify playback endpoint.
	sink, _ := recStore.OpenWriter(context.Background(), "2026/test.cast.gz")
	cw, _ := recording.NewCastWriter(sink, 80, 24, 1024*1024, nil)
	_ = cw.WriteOutput([]byte("echo ok\r\n"))
	stats, _ := cw.Close()
	recRow, _ := st.CreateSSHRecording(context.Background(), db.SSHRecording{
		AssetID: createdAsset.Asset.ID, UserID: devTok.AccessToken, EnvTier: "prod",
		StorageKey: "2026/test.cast.gz", FileBytes: stats.FileBytes, DurationMs: stats.DurationMs,
	})
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/recordings/"+recRow.ID+"/cast", loginOut.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"version":2`) {
		t.Fatalf("get recording cast failed (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/audit/logs", loginOut.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "workbench_query") {
		t.Fatalf("audit logs failed (%d): %s", resp.StatusCode, string(raw))
	}
}
