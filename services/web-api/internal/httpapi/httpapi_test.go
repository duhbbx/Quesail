package httpapi

import (
	"bufio"
	"bytes"
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"encoding/json"
	"encoding/pem"
	"errors"
	"io"
	"mime/multipart"
	"net"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/gorilla/websocket"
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
	"golang.org/x/crypto/ssh"
)

func setupTestServerWithMock(t *testing.T, mockW *worker.MockClient) (*httptest.Server, *db.Store, recording.RecordingStorage) {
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
	if mockW == nil {
		mockW = &worker.MockClient{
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
	}

	cfg := config.Default()
	cfg.DriversDir = filepath.Join(tmp, "drivers")
	auditSvc := audit.NewService(st)
	authSvc := auth.NewService(st, []byte("test-jwt-secret-key-0123456789ab"), 15*time.Minute, 24*time.Hour, 5, time.Minute)
	enforcer := rbac.NewEnforcer(st, authSvc)
	ticketSvc := ticket.NewService(st, vault, mockW, auditSvc)
	ticketSvc.SetDriversDir(cfg.DriversDir)
	inspectSvc := inspection.NewService(st, vault, mockW, auditSvc)
	inspectSvc.SetDriversDir(cfg.DriversDir)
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

func setupTestServer(t *testing.T) (*httptest.Server, *db.Store, recording.RecordingStorage) {
	return setupTestServerWithMock(t, nil)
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
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"sqliteSingleNodeWarning":true`) || !strings.Contains(string(raw), `"bootstrapRequired":true`) {
		t.Fatalf("unexpected health response (%d): %s", resp.StatusCode, string(raw))
	}

	// 2. Bootstrap superadmin + Login + Refresh.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Super Admin", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var bootOut struct {
		AccessToken  string  `json:"accessToken"`
		ExpiresInSec int64   `json:"expiresInSec"`
		User         db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &bootOut)
	if bootOut.AccessToken == "" || bootOut.ExpiresInSec <= 0 || bootOut.User.Username != "admin" {
		t.Fatalf("expected bootstrap token & user, got %s", string(raw))
	}
	if len(resp.Cookies()) == 0 {
		t.Fatalf("expected HttpOnly refresh cookie from bootstrap")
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
		"username": "dev1", "displayName": "Dev 1", "email": "dev1@fin.test", "password": "DevPass123!", "mustResetPw": false, "roleIds": []string{devRoleID},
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

func TestWorkbenchEndpointsAndGuards(t *testing.T) {
	var committedProfiles []worker.Profile
	mockW := &worker.MockClient{
		QueryFn: func(_ context.Context, p worker.QueryParams) (worker.QueryResult, error) {
			return worker.QueryResult{
				Columns:     []string{"id", "mobile_phone"},
				ColumnTypes: []string{"INT8", "VARCHAR"},
				Rows:        [][]any{{1, "13812345678"}},
				ResultSets: []worker.QueryResultSet{
					{
						Columns:     []string{"email"},
						ColumnTypes: []string{"VARCHAR"},
						Rows:        [][]any{{"alice@example.com"}},
						ElapsedMs:   2,
					},
				},
				ElapsedMs: 9,
			}, nil
		},
		CatalogFn: func(_ context.Context, p worker.CatalogParams) (worker.CatalogResult, error) {
			return worker.CatalogResult{
				ServerVersion: "16.2",
				Nodes: []worker.CatalogNode{
					{Kind: "schema", Name: "public", Database: "appdb", Expandable: true},
					{Kind: "table", Name: "users", Database: "appdb", Schema: "public", Object: "users", Expandable: true},
					{Kind: "view", Name: "secret_view", Database: "appdb", Schema: "public", Object: "secret_view", Expandable: false},
					{Kind: "materializedView", Name: "mv_stats", Database: "appdb", Schema: "public", Object: "mv_stats", Expandable: false},
				},
			}, nil
		},
		TableDetailFn: func(_ context.Context, p worker.TableDetailParams) (worker.TableDetailResult, error) {
			return worker.TableDetailResult{
				Definition:     json.RawMessage(`{"name":"users","engine":"PostgreSQL"}`),
				DDL:            "CREATE TABLE public.users (id BIGINT PRIMARY KEY, mobile_phone VARCHAR(32));",
				Columns:        json.RawMessage(`[{"name":"id","type":"BIGINT","primaryKey":1,"nullable":false}]`),
				Objects:        json.RawMessage(`[]`),
				Partitions:     json.RawMessage(`[]`),
				Comment:        "用户表",
				PrimaryKeyName: "users_pkey",
				Exists:         true,
			}, nil
		},
		TableDDLPreviewFn: func(_ context.Context, p worker.TableDDLPreviewParams) (worker.TableDDLPreviewResult, error) {
			return worker.TableDDLPreviewResult{
				Statements: []string{"ALTER TABLE public.users ADD COLUMN nickname VARCHAR(64);"},
				PreviewSQL: "ALTER TABLE public.users ADD COLUMN nickname VARCHAR(64);",
			}, nil
		},
		ObjectSourceFn: func(_ context.Context, p worker.ObjectSourceParams) (worker.ObjectSourceResult, error) {
			return worker.ObjectSourceResult{
				Exists:   true,
				Kind:     p.Node.Kind,
				Name:     p.Node.Name,
				Schema:   p.Node.Schema,
				Database: p.Node.Database,
				SQL:      "CREATE FUNCTION public.fn_calc() RETURNS INT AS $$ SELECT 1 $$ LANGUAGE SQL;",
			}, nil
		},
		TableDataFn: func(_ context.Context, p worker.TableDataParams) (worker.TableDataResult, error) {
			return worker.TableDataResult{
				Columns:           []string{"id", "mobile_phone"},
				ColumnTypes:       []string{"INT8", "VARCHAR"},
				Rows:              [][]any{{1, "13812345678"}},
				Editable:          true,
				PrimaryKeyColumns: []string{"id"},
				ElapsedMs:         5,
			}, nil
		},
		DataCommitFn: func(_ context.Context, p worker.DataCommitParams) (worker.DataCommitResult, error) {
			committedProfiles = append(committedProfiles, p.Profile)
			if p.PreviewOnly {
				return worker.DataCommitResult{
					PreviewSQL: "UPDATE public.users SET name = 'bob' WHERE id = 1;",
					Statements: []string{"UPDATE public.users SET name = 'bob' WHERE id = 1;"},
				}, nil
			}
			return worker.DataCommitResult{
				Updated:    1,
				Statements: []string{"UPDATE public.users SET name = 'bob' WHERE id = 1;"},
			}, nil
		},
		ExplainFn: func(_ context.Context, p worker.ExplainParams) (worker.ExplainResult, error) {
			return worker.ExplainResult{
				Columns:     []string{"QUERY PLAN"},
				ColumnTypes: []string{"TEXT"},
				Rows:        [][]any{{"Index Scan using users_pkey on users"}},
				PlanText:    "Index Scan using users_pkey on users",
				ElapsedMs:   3,
			}, nil
		},
		FormatSQLFn: func(_ context.Context, p worker.FormatSQLParams) (worker.FormatSQLResult, error) {
			return worker.FormatSQLResult{FormattedSQL: "SELECT\n  id\nFROM\n  users;"}, nil
		},
		DiagnoseSQLFn: func(_ context.Context, p worker.DiagnoseSQLParams) (worker.DiagnoseSQLResult, error) {
			return worker.DiagnoseSQLResult{
				Diagnostics: []worker.SQLDiagnostic{
					{Severity: "warning", Line: 1, Column: 1, EndLine: 1, EndColumn: 10, Message: "SELECT * 不建议在生产使用", Code: "QS100"},
				},
				Statements: []worker.SQLStatementSummary{
					{Index: 0, Line: 1, Kind: "SELECT", State: "complete", Objects: []string{"users"}},
				},
			}, nil
		},
		CancelFn: func(_ context.Context, requestID string) (bool, error) {
			return requestID == "req-cancel-1", nil
		},
	}

	ts, st, _ := setupTestServerWithMock(t, mockW)
	client := ts.Client()

	// Bootstrap returns token and flips health.bootstrapRequired to false.
	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "root", "displayName": "Root", "password": "RootPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)
	if boot.AccessToken == "" {
		t.Fatalf("expected bootstrap accessToken")
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/health", "", nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"bootstrapRequired":false`) {
		t.Fatalf("expected bootstrapRequired:false after bootstrap (%d): %s", resp.StatusCode, string(raw))
	}

	// Create developer user and project with table scope restricting non-superadmin to "users".
	roles, _ := st.ListRoles(context.Background())
	var devRoleID string
	for _, r := range roles {
		if r.RoleCode == "developer" {
			devRoleID = r.ID
		}
	}
	_, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
		"username": "dev2", "displayName": "Dev 2", "email": "dev2@core.test", "password": "DevPass123!", "mustResetPw": false, "roleIds": []string{devRoleID},
	})
	var devUser struct {
		User db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &devUser)

	_, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/projects", boot.AccessToken, map[string]any{
		"projCode": "core", "projName": "Core",
		"members": []map[string]any{{
			"userId":  devUser.User.ID,
			"isOwner": false,
			"scope":   map[string]any{"tables": []string{"users"}},
		}},
	})
	var proj struct {
		Project db.Project `json:"project"`
	}
	_ = json.Unmarshal(raw, &proj)

	// Login via authSource fallback (no mode field).
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
		"authSource": "local", "username": "dev2", "password": "DevPass123!",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("login with authSource failed (%d): %s", resp.StatusCode, string(raw))
	}
	var devTok struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &devTok)

	// Create PROD and DEV assets.
	_, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"projectId": proj.Project.ID, "assetName": "app-prod", "assetKind": "database",
		"driverKey": "postgresql", "envTier": "prod", "host": "10.0.0.1", "port": 5432,
		"dbName": "appdb", "username": "app", "password": "pw",
	})
	var prodAsset struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &prodAsset)

	_, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"projectId": proj.Project.ID, "assetName": "app-dev", "assetKind": "database",
		"driverKey": "postgresql", "envTier": "dev", "host": "10.0.0.2", "port": 5432,
		"dbName": "appdb", "username": "app", "password": "pw",
	})
	var devAsset struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &devAsset)

	// Query with custom requestId + ResultSets PII masking.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+prodAsset.Asset.ID+"/query", devTok.AccessToken, map[string]any{
		"requestId": "req-q-1",
		"sql":       "SELECT id, mobile_phone FROM users; SELECT email FROM users;",
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"requestId":"req-q-1"`) || !strings.Contains(string(raw), `"maskCount":2`) || !strings.Contains(string(raw), "al***@example.com") {
		t.Fatalf("expected requestId and masked resultSets (%d): %s", resp.StatusCode, string(raw))
	}

	// Superadmin also runs a query on prodAsset for history visibility testing.
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+prodAsset.Asset.ID+"/query", boot.AccessToken, map[string]any{
		"sql": "SELECT 1;",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("superadmin query failed: %d", resp.StatusCode)
	}

	// Catalog filtering: dev2 sees schema + users table, but secret_view and mv_stats are filtered out.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+prodAsset.Asset.ID+"/catalog", devTok.AccessToken, map[string]any{})
	if resp.StatusCode != 200 {
		t.Fatalf("catalog failed (%d): %s", resp.StatusCode, string(raw))
	}
	var catOut worker.CatalogResult
	_ = json.Unmarshal(raw, &catOut)
	if len(catOut.Nodes) != 2 {
		t.Fatalf("expected 2 filtered catalog nodes for dev2, got %+v", catOut.Nodes)
	}
	// Superadmin sees all 4 catalog nodes.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+prodAsset.Asset.ID+"/catalog", boot.AccessToken, map[string]any{})
	_ = json.Unmarshal(raw, &catOut)
	if len(catOut.Nodes) != 4 {
		t.Fatalf("expected 4 catalog nodes for superadmin, got %+v", catOut.Nodes)
	}

	// Table detail, DDL preview, and object source.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+prodAsset.Asset.ID+"/table-detail", devTok.AccessToken, map[string]any{
		"database": "appdb", "schema": "public", "table": "users", "kind": "table",
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "users_pkey") {
		t.Fatalf("table-detail failed (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+prodAsset.Asset.ID+"/table-ddl-preview", devTok.AccessToken, map[string]any{
		"before": map[string]any{"name": "users"},
		"after":  map[string]any{"name": "users", "columns": []any{}},
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "ALTER TABLE public.users") {
		t.Fatalf("table-ddl-preview failed (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+prodAsset.Asset.ID+"/object-source", devTok.AccessToken, map[string]any{
		"node": map[string]any{"kind": "function", "name": "fn_calc", "schema": "public", "database": "appdb"},
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "fn_calc") {
		t.Fatalf("object-source failed (%d): %s", resp.StatusCode, string(raw))
	}

	// TableData: dev2 gets masked rows -> forced read-only!
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+devAsset.Asset.ID+"/table-data", devTok.AccessToken, map[string]any{
		"database": "appdb", "schema": "public", "table": "users", "pageSize": 50, "offset": 0,
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "138****5678") || !strings.Contains(string(raw), `"maskedCount":1`) || !strings.Contains(string(raw), `"editable":false`) || !strings.Contains(string(raw), "当前角色存在字段脱敏策略，禁止直接行内编辑") {
		t.Fatalf("expected masked table-data forced read-only (%d): %s", resp.StatusCode, string(raw))
	}

	// TableData: superadmin gets unmasked rows and editable:true.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+devAsset.Asset.ID+"/table-data", boot.AccessToken, map[string]any{
		"database": "appdb", "schema": "public", "table": "users",
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "13812345678") || !strings.Contains(string(raw), `"maskedCount":0`) || !strings.Contains(string(raw), `"editable":true`) {
		t.Fatalf("expected unmasked editable table-data for superadmin (%d): %s", resp.StatusCode, string(raw))
	}

	// TableData commit: previewOnly works on prod; commit on prod blocked; dev by developer blocked; dev by superadmin succeeds with ReadOnly=false.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+prodAsset.Asset.ID+"/table-data/commit", devTok.AccessToken, map[string]any{
		"database": "appdb", "schema": "public", "table": "users", "previewOnly": true, "changes": map[string]any{"updates": []any{}},
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "UPDATE public.users") {
		t.Fatalf("table-data/commit previewOnly failed (%d): %s", resp.StatusCode, string(raw))
	}

	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+prodAsset.Asset.ID+"/table-data/commit", boot.AccessToken, map[string]any{
		"database": "appdb", "schema": "public", "table": "users", "previewOnly": false, "changes": map[string]any{"updates": []any{}},
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 on prod table-data/commit, got %d", resp.StatusCode)
	}

	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+devAsset.Asset.ID+"/table-data/commit", devTok.AccessToken, map[string]any{
		"database": "appdb", "schema": "public", "table": "users", "previewOnly": false, "changes": map[string]any{"updates": []any{}},
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 on dev table-data/commit without query:write_direct, got %d", resp.StatusCode)
	}

	committedProfiles = nil
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+devAsset.Asset.ID+"/table-data/commit", boot.AccessToken, map[string]any{
		"database": "appdb", "schema": "public", "table": "users", "previewOnly": false, "changes": map[string]any{"updates": []any{}},
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"updated":1`) {
		t.Fatalf("expected dev table-data/commit success (%d): %s", resp.StatusCode, string(raw))
	}
	if len(committedProfiles) != 1 || committedProfiles[0].ReadOnly {
		t.Fatalf("expected worker DataCommit called with ReadOnly=false, got %+v", committedProfiles)
	}

	// Explain, FormatSQL, DiagnoseSQL, Cancel.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+prodAsset.Asset.ID+"/explain", devTok.AccessToken, map[string]any{
		"sql": "SELECT * FROM users WHERE id = 1;", "analyze": false,
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "Index Scan") {
		t.Fatalf("explain failed (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+prodAsset.Asset.ID+"/format-sql", devTok.AccessToken, map[string]any{
		"sql": "select id from users;",
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "formattedSql") {
		t.Fatalf("format-sql failed (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+prodAsset.Asset.ID+"/diagnose-sql", devTok.AccessToken, map[string]any{
		"sql": "SELECT * FROM users;",
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "QS100") {
		t.Fatalf("diagnose-sql failed (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/cancel/req-cancel-1", devTok.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"cancelled":true`) {
		t.Fatalf("cancel failed (%d): %s", resp.StatusCode, string(raw))
	}

	// History: dev2 sees only their 1 query on prodAsset; superadmin sees both queries on prodAsset.
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/workbench/"+prodAsset.Asset.ID+"/history", devTok.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("dev history failed (%d): %s", resp.StatusCode, string(raw))
	}
	var histOut struct {
		Items []db.AuditLog `json:"items"`
	}
	_ = json.Unmarshal(raw, &histOut)
	if len(histOut.Items) != 1 || histOut.Items[0].UserID != devUser.User.ID {
		t.Fatalf("expected 1 own history item for dev2, got %+v", histOut.Items)
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/workbench/"+prodAsset.Asset.ID+"/history", boot.AccessToken, nil)
	_ = json.Unmarshal(raw, &histOut)
	if len(histOut.Items) != 2 {
		t.Fatalf("expected 2 history items for superadmin, got %+v", histOut.Items)
	}
}

func TestEmptyListsSerializeAsJSONArray(t *testing.T) {
	ts, _, _ := setupTestServerWithMock(t, nil)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "root", "displayName": "Root", "password": "RootPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	endpoints := []string{
		"/api/v1/assets",
		"/api/v1/workflows",
		"/api/v1/tickets",
		"/api/v1/inspections/schedules",
		"/api/v1/inspections/reports",
		"/api/v1/recordings",
		"/api/v1/ssh-cmd-rules",
		"/api/v1/projects",
	}
	for _, ep := range endpoints {
		resp, raw = doJSON(t, client, http.MethodGet, ts.URL+ep, boot.AccessToken, nil)
		if resp.StatusCode != 200 {
			t.Fatalf("GET %s returned %d: %s", ep, resp.StatusCode, string(raw))
		}
		if strings.Contains(string(raw), `"items":null`) {
			t.Fatalf("GET %s serialized nil slice as items:null (%s)", ep, string(raw))
		}
		if !strings.Contains(string(raw), `"items":[`) {
			t.Fatalf("GET %s missing items array in %s", ep, string(raw))
		}
	}
}

func TestImportQuesailConnections(t *testing.T) {
	ts, st, _ := setupTestServerWithMock(t, nil)
	client := ts.Client()
	ctx := context.Background()

	// Bootstrap superadmin.
	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "root", "displayName": "Root", "password": "RootPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	// Developer without assets:manage must get 403.
	roles, _ := st.ListRoles(ctx)
	var devRoleID string
	for _, r := range roles {
		if r.RoleCode == "developer" {
			devRoleID = r.ID
		}
	}
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
		"username": "dev_imp", "displayName": "Dev Imp", "email": "devimp@example.com", "password": "DevPass123!", "mustResetPw": false, "roleIds": []string{devRoleID},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create dev user failed: %d", resp.StatusCode)
	}
	_, devLoginRaw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
		"mode": "local", "username": "dev_imp", "password": "DevPass123!",
	})
	var devTok struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(devLoginRaw, &devTok)

	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets/import-quesail", devTok.AccessToken, QuesailImportRequest{})
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 for developer importing quesail connections, got %d", resp.StatusCode)
	}

	// First import: creates group project + fallback "default" project, rewrites loopback hosts,
	// sets ssh vs database kind, normalizes postgres->postgresql, and ignores any password field.
	payload := map[string]any{
		"groups": []map[string]any{
			{"id": "grp-prod", "name": "核心生产"},
		},
		"connections": []map[string]any{
			{
				"id":          "c1",
				"name":        "pg-local",
				"driver":      "postgres",
				"host":        "localhost",
				"port":        5432,
				"database":    "orders",
				"user":        "app",
				"password":    "ShouldNeverBeStored!",
				"groupId":     "grp-prod",
				"environment": "PROD",
				"readOnly":    true,
			},
			{
				"id":          "c2",
				"name":        "bastion-ssh",
				"driver":      "ssh",
				"host":        "127.0.0.1",
				"port":        22,
				"user":        "ops",
				"groupId":     "grp-prod",
				"environment": "unknown-tier",
			},
			{
				"id":          "c3",
				"name":        "dm-ungrouped",
				"driver":      "dameng",
				"host":        "::1",
				"port":        5236,
				"database":    "SYSDBA",
				"user":        "SYSDBA",
				"groupId":     "",
				"environment": "test",
			},
			{
				"id":   "c-empty",
				"name": "   ",
			},
		},
		"rewriteLocalhostToDockerHost": true,
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets/import-quesail", boot.AccessToken, payload)
	if resp.StatusCode != 200 {
		t.Fatalf("import-quesail failed (%d): %s", resp.StatusCode, string(raw))
	}
	var res QuesailImportResult
	if err := json.Unmarshal(raw, &res); err != nil {
		t.Fatalf("decode result: %v", err)
	}
	if res.ImportedProjects != 2 || res.ImportedAssets != 3 || res.SkippedAssets != 0 || res.TotalInput != 4 {
		t.Fatalf("unexpected import result: %+v", res)
	}

	// Verify projects created.
	projects, err := st.ListProjects(ctx, "", 0)
	if err != nil {
		t.Fatalf("ListProjects: %v", err)
	}
	projByCode := map[string]db.Project{}
	for _, p := range projects {
		projByCode[p.ProjCode] = p
	}
	if projByCode["grp-prod"].ProjName != "核心生产" {
		t.Fatalf("expected grp-prod project, got %+v", projByCode)
	}
	if projByCode["default"].ProjName != "默认分组" {
		t.Fatalf("expected default fallback project, got %+v", projByCode)
	}

	// Verify assets, kinds, drivers, rewritten hosts, and empty SecretBlob/HasSecret.
	assets, err := st.ListAssets(ctx, nil, "")
	if err != nil {
		t.Fatalf("ListAssets: %v", err)
	}
	if len(assets) != 3 {
		t.Fatalf("expected 3 assets, got %d", len(assets))
	}
	byName := map[string]db.Asset{}
	for _, a := range assets {
		byName[a.AssetName] = a
		if a.SecretBlob != "" || a.HasSecret {
			t.Fatalf("expected zero secret on imported asset %s, got HasSecret=%v SecretBlob=%q", a.AssetName, a.HasSecret, a.SecretBlob)
		}
		if a.Host != "host.docker.internal" {
			t.Fatalf("expected rewritten host.docker.internal for %s, got %q", a.AssetName, a.Host)
		}
	}
	if a := byName["pg-local"]; a.AssetKind != "database" || a.DriverKey != "postgresql" || a.EnvTier != "prod" || !a.ReadOnly || a.ProjectID != projByCode["grp-prod"].ID {
		t.Fatalf("unexpected pg-local asset: %+v", a)
	}
	if a := byName["bastion-ssh"]; a.AssetKind != "ssh" || a.DriverKey != "ssh" || a.EnvTier != "dev" || a.ProjectID != projByCode["grp-prod"].ID {
		t.Fatalf("unexpected bastion-ssh asset: %+v", a)
	}
	if a := byName["dm-ungrouped"]; a.AssetKind != "database" || a.DriverKey != "dameng" || a.EnvTier != "test" || a.ProjectID != projByCode["default"].ID {
		t.Fatalf("unexpected dm-ungrouped asset: %+v", a)
	}

	// Repeat import must be idempotent (0 projects, 0 assets, 3 skipped).
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets/import-quesail", boot.AccessToken, payload)
	if resp.StatusCode != 200 {
		t.Fatalf("repeat import failed (%d): %s", resp.StatusCode, string(raw))
	}
	var repeatRes QuesailImportResult
	_ = json.Unmarshal(raw, &repeatRes)
	if repeatRes.ImportedProjects != 0 || repeatRes.ImportedAssets != 0 || repeatRes.SkippedAssets != 3 || repeatRes.TotalInput != 4 {
		t.Fatalf("expected idempotent repeat result, got %+v", repeatRes)
	}

	// Verify audit trail recorded.
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/audit/logs?action=import_quesail_connections", boot.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "import_quesail_connections") {
		t.Fatalf("expected audit log entry (%d): %s", resp.StatusCode, string(raw))
	}
}

func TestWorkbenchExtensionsAIMultimodalAndMigration(t *testing.T) {
	ctx := context.Background()
	ts, st, _ := setupTestServer(t)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "root", "displayName": "Root", "password": "RootPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	// 1. Saved Queries CRUD
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/saved-queries", boot.AccessToken, map[string]any{
		"title":      "团队订单统计",
		"sql":        "SELECT COUNT(*) FROM orders;",
		"tags":       []string{"团队", "统计"},
		"visibility": "team",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("create saved query failed (%d): %s", resp.StatusCode, string(raw))
	}
	var sqCreate struct {
		Item db.SavedQuery `json:"item"`
	}
	_ = json.Unmarshal(raw, &sqCreate)
	if sqCreate.Item.ID == "" || sqCreate.Item.Visibility != "team" {
		t.Fatalf("unexpected saved query item: %+v", sqCreate.Item)
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/workbench/saved-queries", boot.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "团队订单统计") {
		t.Fatalf("list saved queries failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 2. AI Config encryption & Copilot fallback
	resp, raw = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/ai/config", boot.AccessToken, map[string]any{
		"provider":    "openai-compatible",
		"baseUrl":     "",
		"model":       "gpt-4o-mini",
		"apiKey":      "sk-secret-test-key-999",
		"temperature": 0.1,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("put ai config failed (%d): %s", resp.StatusCode, string(raw))
	}
	if strings.Contains(string(raw), "sk-secret-test-key-999") || !strings.Contains(string(raw), `"hasApiKey":true`) {
		t.Fatalf("expected encrypted apiKey with hasApiKey=true and zero leakage, got %s", string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/chat", boot.AccessToken, map[string]any{
		"mode":          "optimize",
		"currentSql":    "SELECT * FROM orders;",
		"schemaSummary": "orders(id, status, amount_cents)",
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "SELECT *") {
		t.Fatalf("ai chat fallback failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 3. Create source dev asset & prod target asset + background migration (enforces dryRun on prod)
	proj := db.Project{ProjCode: "mig-proj", ProjName: "Migration Project"}
	proj, err := st.CreateProject(ctx, proj, nil)
	if err != nil {
		t.Fatalf("CreateProject: %v", err)
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"projectId": proj.ID,
		"assetName": "dev-src-mysql",
		"assetKind": "database",
		"driverKey": "mysql",
		"envTier":   "dev",
		"host":      "127.0.0.1",
		"port":      3306,
		"dbName":    "app_dev",
		"username":  "dev",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create dev asset failed (%d): %s", resp.StatusCode, string(raw))
	}
	var devResp struct{ Asset db.Asset }
	_ = json.Unmarshal(raw, &devResp)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"projectId": proj.ID,
		"assetName": "prod-tgt-pg",
		"assetKind": "database",
		"driverKey": "postgresql",
		"envTier":   "prod",
		"host":      "127.0.0.1",
		"port":      5432,
		"dbName":    "app_prod",
		"username":  "pg",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create prod asset failed (%d): %s", resp.StatusCode, string(raw))
	}
	var prodResp struct{ Asset db.Asset }
	_ = json.Unmarshal(raw, &prodResp)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/migrations", boot.AccessToken, map[string]any{
		"jobName":       "dev->prod dry run test",
		"sourceAssetId": devResp.Asset.ID,
		"targetAssetId": prodResp.Asset.ID,
		"tables":        []string{"public.orders"},
		"options": map[string]any{
			"includeDdl":     true,
			"includeData":    true,
			"deferIndexesFk": true,
			"dryRun":         false,
		},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create migration job failed (%d): %s", resp.StatusCode, string(raw))
	}
	var migResp struct {
		Job db.MigrationJob `json:"job"`
	}
	_ = json.Unmarshal(raw, &migResp)
	if !migResp.Job.Options.DryRun {
		t.Fatalf("expected forced dryRun=true on prod target asset")
	}

	// Wait briefly for mock background migration goroutine to finish.
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		j, err := st.GetMigrationJob(ctx, migResp.Job.ID)
		if err == nil && j.JobState == "completed" {
			break
		}
		time.Sleep(25 * time.Millisecond)
	}
	jFinal, err := st.GetMigrationJob(ctx, migResp.Job.ID)
	if err != nil || jFinal.JobState != "completed" {
		t.Fatalf("expected migration job completed, got err=%v state=%s", err, jFinal.JobState)
	}

	// 4. Redis destructive command blocked on prod
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"projectId": proj.ID,
		"assetName": "prod-redis",
		"assetKind": "database",
		"driverKey": "redis",
		"envTier":   "prod",
		"host":      "127.0.0.1",
		"port":      6379,
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create prod redis failed (%d): %s", resp.StatusCode, string(raw))
	}
	var redisResp struct{ Asset db.Asset }
	_ = json.Unmarshal(raw, &redisResp)
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/multimodal/"+redisResp.Asset.ID+"/redis/command", boot.AccessToken, map[string]any{
		"db":      0,
		"command": "FLUSHALL",
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 for prod FLUSHALL, got (%d): %s", resp.StatusCode, string(raw))
	}
}

func TestWorkbenchMetadataWarmCompleteAndSemanticDiagnose(t *testing.T) {
	ctx := context.Background()
	var warmCalls, completeCalls, invalidateCalls int
	var lastDiagConnID string
	var lastDiagHasProfile bool

	mk := &worker.MockClient{
		WarmMetadataFn: func(_ context.Context, p worker.WarmMetadataParams) (worker.WarmMetadataResult, error) {
			warmCalls++
			return worker.WarmMetadataResult{
				Ready:       true,
				FromCache:   false,
				Database:    p.Database,
				ObjectCount: 3,
				TableCount:  2,
				Tables: map[string][]string{
					"public.orders":     {"id", "status"},
					"orders":            {"id", "status"},
					"public.secret_log": {"id", "token"},
					"secret_log":        {"id", "token"},
				},
			}, nil
		},
		CompleteSQLFn: func(_ context.Context, p worker.CompleteSQLParams) (worker.CompleteSQLResult, error) {
			completeCalls++
			return worker.CompleteSQLResult{
				From:          p.Cursor,
				To:            p.Cursor,
				MetadataFresh: true,
				Items: []worker.CompletionItem{
					{Label: "orders", InsertText: "orders", Kind: "table", Priority: 90, From: p.Cursor, To: p.Cursor},
					{Label: "secret_log", InsertText: "secret_log", Kind: "table", Priority: 80, From: p.Cursor, To: p.Cursor},
				},
			}, nil
		},
		DiagnoseSQLFn: func(_ context.Context, p worker.DiagnoseSQLParams) (worker.DiagnoseSQLResult, error) {
			lastDiagConnID = p.ConnectionID
			lastDiagHasProfile = p.Profile != nil
			return worker.DiagnoseSQLResult{
				Diagnostics:        []worker.SQLDiagnostic{},
				Statements:         []worker.SQLStatementSummary{},
				MetadataFresh:      true,
				CatalogObjectCount: 3,
			}, nil
		},
		InvalidateMetadataFn: func(_ context.Context, p worker.InvalidateMetadataParams) (worker.InvalidateMetadataResult, error) {
			invalidateCalls++
			return worker.InvalidateMetadataResult{Invalidated: 2}, nil
		},
	}

	ts, st, _ := setupTestServerWithMock(t, mk)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "root", "displayName": "Root", "password": "RootPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	// Non-superadmin user restricted to orders* tables
	roles, _ := st.ListRoles(ctx)
	var devRoleID string
	for _, r := range roles {
		if r.RoleCode == "developer" {
			devRoleID = r.ID
			break
		}
	}
	_, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
		"username": "devmeta", "displayName": "Dev Meta", "email": "devmeta@example.com", "password": "DevMeta#123456", "mustResetPw": false, "roleIds": []string{devRoleID},
	})
	var devUser struct {
		User db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &devUser)

	_, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/projects", boot.AccessToken, map[string]any{
		"projCode": "wb-meta", "projName": "Workbench Meta",
		"members": []map[string]any{{
			"userId":  devUser.User.ID,
			"isOwner": false,
			"scope":   map[string]any{"tables": []string{"orders*"}},
		}},
	})
	var proj struct {
		Project db.Project `json:"project"`
	}
	_ = json.Unmarshal(raw, &proj)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"projectId": proj.Project.ID,
		"assetName": "dev-pg",
		"assetKind": "database",
		"driverKey": "postgresql",
		"envTier":   "dev",
		"host":      "127.0.0.1",
		"port":      5432,
		"dbName":    "appdb",
		"username":  "dev",
		"password":  "pw",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create asset failed (%d): %s", resp.StatusCode, string(raw))
	}
	var assetResp struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &assetResp)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
		"authSource": "local", "username": "devmeta", "password": "DevMeta#123456",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("login failed (%d): %s", resp.StatusCode, string(raw))
	}
	var devTok struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &devTok)

	// 1. warm-metadata filters restricted tables for non-superadmin
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+assetResp.Asset.ID+"/warm-metadata", devTok.AccessToken, map[string]any{
		"database": "appdb",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("warm-metadata failed (%d): %s", resp.StatusCode, string(raw))
	}
	if !strings.Contains(string(raw), `"orders"`) || strings.Contains(string(raw), `"secret_log"`) {
		t.Fatalf("expected RBAC filtered warm tables (only orders, no secret_log), got: %s", string(raw))
	}

	// 2. complete-sql forwards cursor & filters restricted tables for non-superadmin
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+assetResp.Asset.ID+"/complete-sql", devTok.AccessToken, map[string]any{
		"database": "appdb",
		"sql":      "SELECT * FROM ",
		"cursor":   14,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("complete-sql failed (%d): %s", resp.StatusCode, string(raw))
	}
	if !strings.Contains(string(raw), `"orders"`) || strings.Contains(string(raw), `"secret_log"`) {
		t.Fatalf("expected RBAC filtered completion items, got: %s", string(raw))
	}

	// 3. diagnose-sql forwards connectionId & profile
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+assetResp.Asset.ID+"/diagnose-sql", boot.AccessToken, map[string]any{
		"database": "appdb",
		"sql":      "SELECT * FROM orders;",
	})
	if resp.StatusCode != 200 || lastDiagConnID != assetResp.Asset.ID || !lastDiagHasProfile {
		t.Fatalf("diagnose-sql failed to forward connID/profile (status=%d conn=%s hasProf=%v): %s", resp.StatusCode, lastDiagConnID, lastDiagHasProfile, string(raw))
	}

	// 4. invalidate-metadata hits worker
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+assetResp.Asset.ID+"/invalidate-metadata", boot.AccessToken, map[string]any{
		"database": "appdb",
	})
	if resp.StatusCode != 200 || invalidateCalls != 1 || warmCalls != 1 || completeCalls != 1 {
		t.Fatalf("expected invalidate=1 warm=1 complete=1, got status=%d inv=%d warm=%d comp=%d raw=%s", resp.StatusCode, invalidateCalls, warmCalls, completeCalls, string(raw))
	}
}

func TestUserCreateAndRoleAssignment(t *testing.T) {
	ts, _, _ := setupTestServer(t)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin_user_test", "displayName": "Admin", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/roles", boot.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("list roles failed (%d): %s", resp.StatusCode, string(raw))
	}
	var roleList struct {
		Items []db.Role `json:"items"`
	}
	_ = json.Unmarshal(raw, &roleList)
	var devRoleID, dbaRoleID string
	for _, r := range roleList.Items {
		if r.RoleCode == "developer" {
			devRoleID = r.ID
		} else if r.RoleCode == "dba" {
			dbaRoleID = r.ID
		}
	}
	if devRoleID == "" || dbaRoleID == "" {
		t.Fatalf("expected builtin developer & dba roles, got %+v", roleList.Items)
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
		"username":    "qa_user",
		"displayName": "QA Engineer",
		"email":       "qa@example.com",
		"password":    "QaPass123!",
		"roleIds":     []string{devRoleID},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create user failed (%d): %s", resp.StatusCode, string(raw))
	}
	var created struct {
		User db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &created)
	if len(created.User.RoleIDs) != 1 || created.User.RoleIDs[0] != devRoleID || len(created.User.RoleNames) != 1 {
		t.Fatalf("expected created user to contain dev role projection, got %+v", created.User)
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/users?username=qa_user", boot.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("list users failed (%d): %s", resp.StatusCode, string(raw))
	}
	var listed struct {
		Items []db.User `json:"items"`
	}
	_ = json.Unmarshal(raw, &listed)
	if len(listed.Items) != 1 || len(listed.Items[0].RoleIDs) != 1 || listed.Items[0].RoleIDs[0] != devRoleID {
		t.Fatalf("expected GET /users to return qa_user with dev role, got %+v", listed.Items)
	}

	resp, raw = doJSON(t, client, http.MethodPatch, ts.URL+"/api/v1/users/"+created.User.ID, boot.AccessToken, map[string]any{
		"roleIds":      []string{devRoleID, dbaRoleID},
		"replaceRoles": true,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("patch roles failed (%d): %s", resp.StatusCode, string(raw))
	}
	var patched struct {
		User db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &patched)
	if len(patched.User.RoleIDs) != 2 || len(patched.User.RoleNames) != 2 {
		t.Fatalf("expected 2 roles after PATCH, got %+v", patched.User)
	}

	// Toggling isActive without passing roleIds must preserve existing roles.
	resp, raw = doJSON(t, client, http.MethodPatch, ts.URL+"/api/v1/users/"+created.User.ID, boot.AccessToken, map[string]any{
		"isActive": false,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("patch isActive failed (%d): %s", resp.StatusCode, string(raw))
	}
	_ = json.Unmarshal(raw, &patched)
	if patched.User.IsActive || len(patched.User.RoleIDs) != 2 {
		t.Fatalf("expected user disabled while keeping 2 roles, got %+v", patched.User)
	}
}

func TestPendingTicketCountAndFilter(t *testing.T) {
	ts, st, _ := setupTestServer(t)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Super Admin", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string  `json:"accessToken"`
		User        db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &boot)

	roles, _ := st.ListRoles(context.Background())
	var devRoleID, dbaRoleID string
	for _, r := range roles {
		switch r.RoleCode {
		case "developer":
			devRoleID = r.ID
		case "dba":
			dbaRoleID = r.ID
		}
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
		"username": "dba_approver", "displayName": "DBA Approver", "email": "dba@example.com", "password": "DbaPass123!", "mustResetPw": false, "roleIds": []string{dbaRoleID},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create dba user failed (%d): %s", resp.StatusCode, string(raw))
	}
	var dbaCreated struct {
		User db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &dbaCreated)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
		"username": "dev_requester", "displayName": "Dev Requester", "email": "devreq@example.com", "password": "DevPass123!", "mustResetPw": false, "roleIds": []string{devRoleID},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create dev user failed (%d): %s", resp.StatusCode, string(raw))
	}
	var devCreated struct {
		User db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &devCreated)

	loginUser := func(username, password string) string {
		r, b := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
			"mode": "local", "username": username, "password": password,
		})
		if r.StatusCode != 200 {
			t.Fatalf("login %s failed (%d): %s", username, r.StatusCode, string(b))
		}
		var out struct {
			AccessToken string `json:"accessToken"`
		}
		_ = json.Unmarshal(b, &out)
		return out.AccessToken
	}
	dbaToken := loginUser("dba_approver", "DbaPass123!")
	devToken := loginUser("dev_requester", "DevPass123!")

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/projects", boot.AccessToken, map[string]any{
		"projCode": "gov", "projName": "Governance",
		"members": []map[string]any{
			{"userId": dbaCreated.User.ID, "isOwner": false},
			{"userId": devCreated.User.ID, "isOwner": false},
		},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create project failed (%d): %s", resp.StatusCode, string(raw))
	}
	var projOut struct {
		Project db.Project `json:"project"`
	}
	_ = json.Unmarshal(raw, &projOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"projectId": projOut.Project.ID, "assetName": "gov-pg", "assetKind": "database",
		"driverKey": "postgresql", "envTier": "prod", "host": "10.0.1.8", "port": 5432,
		"dbName": "gov", "username": "app", "password": "Secret123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create asset failed (%d): %s", resp.StatusCode, string(raw))
	}
	var assetOut struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &assetOut)

	createAndPublishWF := func(name string, approvalNode workflow.Node) string {
		g := workflow.Graph{
			Nodes: []workflow.Node{
				{ID: "s", Type: workflow.NodeStart},
				approvalNode,
				{ID: "e", Type: workflow.NodeEnd},
			},
			Edges: []workflow.Edge{
				{ID: "e1", Source: "s", Target: approvalNode.ID},
				{ID: "e2", Source: approvalNode.ID, Target: "e"},
			},
		}
		r, b := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workflows", boot.AccessToken, map[string]any{
			"tplName": name, "isEnabled": true, "graph": g,
		})
		if r.StatusCode != 201 {
			t.Fatalf("save workflow failed (%d): %s", r.StatusCode, string(b))
		}
		var wf struct {
			Template db.WorkflowTemplate `json:"template"`
		}
		_ = json.Unmarshal(b, &wf)
		r, b = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workflows/"+wf.Template.ID+"/publish", boot.AccessToken, map[string]any{})
		if r.StatusCode != 200 {
			t.Fatalf("publish workflow failed (%d): %s", r.StatusCode, string(b))
		}
		return wf.Template.ID
	}

	wfSingleID := createAndPublishWF("DBA Single", workflow.Node{
		ID:   "a1",
		Type: workflow.NodeApproval,
		Data: workflow.NodeData{Mode: workflow.ApprovalSingle, AssigneeRoles: []string{"dba"}},
	})
	wfAllID := createAndPublishWF("DBA Countersign", workflow.Node{
		ID:   "a1",
		Type: workflow.NodeApproval,
		Data: workflow.NodeData{Mode: workflow.ApprovalAll, AssigneeUsers: []string{dbaCreated.User.ID, boot.User.ID}},
	})

	pendingCount := func(tok string) int {
		r, b := doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/tickets/pending-count", tok, nil)
		if r.StatusCode != 200 {
			t.Fatalf("pending-count failed (%d): %s", r.StatusCode, string(b))
		}
		var res struct {
			Count int `json:"count"`
		}
		_ = json.Unmarshal(b, &res)
		return res.Count
	}
	pendingList := func(tok string) []db.Ticket {
		r, b := doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/tickets?pendingMe=true", tok, nil)
		if r.StatusCode != 200 {
			t.Fatalf("list pendingMe failed (%d): %s", r.StatusCode, string(b))
		}
		var res struct {
			Items []db.Ticket `json:"items"`
		}
		_ = json.Unmarshal(b, &res)
		return res.Items
	}

	if c := pendingCount(dbaToken); c != 0 {
		t.Fatalf("expected 0 initial pending approvals for dba, got %d", c)
	}

	// Submit ticket 1 (assigned to dba role) and ticket 2 (countersign by dba_approver + admin).
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets", devToken, map[string]any{
		"ticketKind": "sql_change", "projectId": projOut.Project.ID, "assetId": assetOut.Asset.ID,
		"title": "Ticket 1", "workflowTplId": wfSingleID,
		"payload": map[string]any{"sql": "INSERT INTO t(id) VALUES (1);"},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create ticket 1 failed (%d): %s", resp.StatusCode, string(raw))
	}
	var tkt1 struct {
		Ticket db.Ticket `json:"ticket"`
	}
	_ = json.Unmarshal(raw, &tkt1)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets", devToken, map[string]any{
		"ticketKind": "sql_change", "projectId": projOut.Project.ID, "assetId": assetOut.Asset.ID,
		"title": "Ticket 2", "workflowTplId": wfAllID,
		"payload": map[string]any{"sql": "INSERT INTO t(id) VALUES (2);"},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create ticket 2 failed (%d): %s", resp.StatusCode, string(raw))
	}
	var tkt2 struct {
		Ticket db.Ticket `json:"ticket"`
	}
	_ = json.Unmarshal(raw, &tkt2)

	if c := pendingCount(dbaToken); c != 2 {
		t.Fatalf("expected 2 pending approvals for dba, got %d", c)
	}
	if list := pendingList(dbaToken); len(list) != 2 {
		t.Fatalf("expected 2 items in ?pendingMe=true for dba, got %d", len(list))
	}
	if c := pendingCount(devToken); c != 0 {
		t.Fatalf("expected 0 pending approvals for dev_requester, got %d", c)
	}
	if c := pendingCount(boot.AccessToken); c != 2 {
		t.Fatalf("expected 2 pending approvals for superadmin, got %d", c)
	}

	// DBA approves countersign Ticket 2: ticket stays pending for admin, but disappears from DBA's pending count.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+tkt2.Ticket.ID+"/approve", dbaToken, map[string]any{
		"decision": "approve", "remark": "lgtm",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("dba approve ticket 2 failed (%d): %s", resp.StatusCode, string(raw))
	}
	if c := pendingCount(dbaToken); c != 1 {
		t.Fatalf("expected dba pending count to drop to 1 after countersign approval, got %d", c)
	}
	if c := pendingCount(boot.AccessToken); c != 2 {
		t.Fatalf("expected superadmin still to have 2 pending approvals, got %d", c)
	}

	// DBA approves single Ticket 1 -> DBA drops to 0.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+tkt1.Ticket.ID+"/approve", dbaToken, map[string]any{
		"decision": "approve", "remark": "approved",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("dba approve ticket 1 failed (%d): %s", resp.StatusCode, string(raw))
	}
	if c := pendingCount(dbaToken); c != 0 {
		t.Fatalf("expected dba pending count to drop to 0, got %d", c)
	}
}

func TestDriverManagementUploadListDelete(t *testing.T) {
	var seenJdbcJar string
	mockW := &worker.MockClient{
		SchemaFn: func(_ context.Context, p worker.SchemaParams) (worker.SchemaResult, error) {
			seenJdbcJar = p.Profile.Options["jdbcDriverJar"]
			return worker.SchemaResult{Databases: []string{p.Database}}, nil
		},
	}
	ts, _, _ := setupTestServerWithMock(t, mockW)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Super Admin", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	// 1. List drivers initially -> dameng present and not installed.
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/drivers", boot.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("GET /drivers failed (%d): %s", resp.StatusCode, string(raw))
	}
	if !strings.Contains(string(raw), `"driverKey":"dameng"`) || !strings.Contains(string(raw), `"runtime"`) {
		t.Fatalf("unexpected drivers payload: %s", string(raw))
	}

	uploadJar := func(driverKey, filename string, content []byte) (*http.Response, []byte) {
		var body bytes.Buffer
		mw := multipart.NewWriter(&body)
		fw, err := mw.CreateFormFile("file", filename)
		if err != nil {
			t.Fatalf("CreateFormFile: %v", err)
		}
		_, _ = fw.Write(content)
		_ = mw.Close()
		req, err := http.NewRequest(http.MethodPost, ts.URL+"/api/v1/drivers/"+driverKey+"/jar", &body)
		if err != nil {
			t.Fatalf("NewRequest: %v", err)
		}
		req.Header.Set("Content-Type", mw.FormDataContentType())
		req.Header.Set("Authorization", "Bearer "+boot.AccessToken)
		r, err := client.Do(req)
		if err != nil {
			t.Fatalf("upload failed: %v", err)
		}
		defer r.Body.Close()
		b, _ := io.ReadAll(r.Body)
		return r, b
	}

	// 2. Reject invalid non-ZIP file upload.
	resp, _ = uploadJar("dameng", "DmJdbcDriver18.jar", []byte("not-a-valid-zip-header"))
	if resp.StatusCode != 400 {
		t.Fatalf("expected 400 for non-ZIP payload, got %d", resp.StatusCode)
	}

	// 3. Accept valid PK\x03\x04 JAR upload and verify persistence + asset BuildWorkerProfile resolution.
	resp, raw = uploadJar("dameng", "DmJdbcDriver18.jar", []byte{'P', 'K', 0x03, 0x04, 0x14, 0x00, 0x00, 0x00})
	if resp.StatusCode != 200 {
		t.Fatalf("valid jar upload failed (%d): %s", resp.StatusCode, string(raw))
	}
	var uploaded struct {
		Driver struct {
			DriverKey string `json:"driverKey"`
			Installed bool   `json:"installed"`
			JarName   string `json:"jarName"`
			JarPath   string `json:"jarPath"`
		} `json:"driver"`
	}
	_ = json.Unmarshal(raw, &uploaded)
	if !uploaded.Driver.Installed || uploaded.Driver.JarName != "DmJdbcDriver18.jar" || uploaded.Driver.JarPath == "" {
		t.Fatalf("unexpected uploaded driver item: %+v", uploaded.Driver)
	}
	if _, err := os.Stat(uploaded.Driver.JarPath); err != nil {
		t.Fatalf("expected uploaded jar on disk at %s: %v", uploaded.Driver.JarPath, err)
	}

	// Create project & Dameng asset without jdbcDriverJar option, verify worker receives resolved path via BuildWorkerProfile.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/projects", boot.AccessToken, map[string]any{
		"projCode": "dm", "projName": "Dameng",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create project failed (%d): %s", resp.StatusCode, string(raw))
	}
	var dmProj struct {
		Project db.Project `json:"project"`
	}
	_ = json.Unmarshal(raw, &dmProj)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"projectId": dmProj.Project.ID, "assetName": "dm-test", "assetKind": "database",
		"driverKey": "dameng", "envTier": "test", "host": "10.0.1.9", "port": 5236,
		"dbName": "DAMENG", "username": "SYSDBA", "password": "Secret123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create dameng asset failed (%d): %s", resp.StatusCode, string(raw))
	}
	var dmAsset struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &dmAsset)

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/workbench/"+dmAsset.Asset.ID+"/schema", boot.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("schema call failed (%d): %s", resp.StatusCode, string(raw))
	}
	if seenJdbcJar != uploaded.Driver.JarPath {
		t.Fatalf("expected BuildWorkerProfile to inject jdbcDriverJar=%q, got %q", uploaded.Driver.JarPath, seenJdbcJar)
	}

	resp, raw = doJSON(t, client, http.MethodDelete, ts.URL+"/api/v1/drivers/dameng/jar", boot.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("delete jar failed (%d): %s", resp.StatusCode, string(raw))
	}
	if !strings.Contains(string(raw), `"installed":false`) {
		t.Fatalf("expected installed:false after delete, got %s", string(raw))
	}
	if _, err := os.Stat(uploaded.Driver.JarPath); !os.IsNotExist(err) {
		t.Fatalf("expected jar to be removed from disk, got err=%v", err)
	}
}

func TestRealtimeEventsStreamWSTicketAndSQLLSP(t *testing.T) {
	mockW := &worker.MockClient{
		DiagnoseSQLFn: func(_ context.Context, p worker.DiagnoseSQLParams) (worker.DiagnoseSQLResult, error) {
			return worker.DiagnoseSQLResult{
				Diagnostics: []worker.SQLDiagnostic{
					{Severity: "warning", Line: 1, Column: 1, EndLine: 1, EndColumn: 7, Message: "避免 SELECT *", Code: "QS101"},
				},
				MetadataFresh:      true,
				CatalogObjectCount: 1,
			}, nil
		},
		CompleteSQLFn: func(_ context.Context, p worker.CompleteSQLParams) (worker.CompleteSQLResult, error) {
			return worker.CompleteSQLResult{
				Items:         []worker.CompletionItem{{Label: "orders", Kind: "table", Detail: "public.orders"}},
				MetadataFresh: true,
			}, nil
		},
		SymbolInfoFn: func(_ context.Context, p worker.SymbolInfoParams) (worker.SymbolInfoResult, error) {
			return worker.SymbolInfoResult{
				Found:     true,
				Kind:      "table",
				Name:      "orders",
				Schema:    "public",
				TableName: "orders",
				Comment:   "Orders table",
			}, nil
		},
	}
	ts, _, _ := setupTestServerWithMock(t, mockW)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Super Admin", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	// 1. Issue single-use WS ticket -> valid once, rejected on replay.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/ws-ticket", boot.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("issue ws-ticket failed (%d): %s", resp.StatusCode, string(raw))
	}
	var tktOut struct {
		Ticket string `json:"ticket"`
	}
	_ = json.Unmarshal(raw, &tktOut)
	if tktOut.Ticket == "" {
		t.Fatalf("expected non-empty ws ticket, got %s", string(raw))
	}

	// Create project & asset for LSP test.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/projects", boot.AccessToken, map[string]any{
		"projCode": "rt", "projName": "Realtime",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create project failed (%d): %s", resp.StatusCode, string(raw))
	}
	var projOut struct {
		Project db.Project `json:"project"`
	}
	_ = json.Unmarshal(raw, &projOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"projectId": projOut.Project.ID, "assetName": "rt-pg", "assetKind": "database",
		"driverKey": "postgresql", "envTier": "test", "host": "127.0.0.1", "port": 5432, "dbName": "rt",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create asset failed (%d): %s", resp.StatusCode, string(raw))
	}
	var assetOut struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &assetOut)

	// 2. Connect SSE /api/v1/events/stream and verify connected + initial count + live push on ticket creation.
	sseCtx, sseCancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer sseCancel()
	sseReq, _ := http.NewRequestWithContext(sseCtx, http.MethodGet, ts.URL+"/api/v1/events/stream", nil)
	sseReq.Header.Set("Authorization", "Bearer "+boot.AccessToken)
	sseResp, err := client.Do(sseReq)
	if err != nil || sseResp.StatusCode != 200 {
		t.Fatalf("open SSE stream failed: resp=%v err=%v", sseResp, err)
	}
	defer sseResp.Body.Close()

	evCh := make(chan string, 16)
	go func() {
		scanner := bufio.NewScanner(sseResp.Body)
		for scanner.Scan() {
			line := scanner.Text()
			if strings.HasPrefix(line, "event: ") {
				evCh <- strings.TrimPrefix(line, "event: ")
			}
		}
	}()

	waitEvent := func(want string) {
		deadline := time.After(3 * time.Second)
		for {
			select {
			case got := <-evCh:
				if got == want {
					return
				}
			case <-deadline:
				t.Fatalf("timed out waiting for SSE event %q", want)
			}
		}
	}
	waitEvent("connected")
	waitEvent("ticket.pending_count")

	// Create workflow (using React Flow quesailNode shape like presets) + ticket -> should push ticket.updated on SSE stream without polling.
	g := workflow.Graph{
		Nodes: []workflow.Node{
			{ID: "s", Type: "quesailNode", Data: workflow.NodeData{Kind: workflow.NodeStart}},
			{ID: "a", Type: "quesailNode", Data: workflow.NodeData{Kind: workflow.NodeApproval, Mode: workflow.ApprovalSingle, AssigneeRoles: []string{"dba"}}},
			{ID: "e", Type: "quesailNode", Data: workflow.NodeData{Kind: workflow.NodeEnd}},
		},
		Edges: []workflow.Edge{
			{ID: "e1", Source: "s", Target: "a"},
			{ID: "e2", Source: "a", Target: "e"},
		},
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workflows", boot.AccessToken, map[string]any{
		"tplName": "RT Flow", "isEnabled": true, "graph": g,
	})
	var wf struct {
		Template db.WorkflowTemplate `json:"template"`
	}
	_ = json.Unmarshal(raw, &wf)
	_, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workflows/"+wf.Template.ID+"/publish", boot.AccessToken, map[string]any{})
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets", boot.AccessToken, map[string]any{
		"ticketKind": "sql_change", "projectId": projOut.Project.ID, "assetId": assetOut.Asset.ID,
		"title": "SSE Push Check", "workflowTplId": wf.Template.ID,
		"payload": map[string]any{"sql": "SELECT 1;"},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create ticket failed (%d): %s", resp.StatusCode, string(raw))
	}
	waitEvent("ticket.updated")
	waitEvent("ticket.pending_count")
	pResp, pRaw := doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/tickets/pending-count", boot.AccessToken, nil)
	if pResp.StatusCode != 200 {
		t.Fatalf("pending-count failed (%d): %s", pResp.StatusCode, string(pRaw))
	}
	var pCount struct {
		Count int `json:"count"`
	}
	_ = json.Unmarshal(pRaw, &pCount)
	if pCount.Count < 1 {
		t.Fatalf("expected pending-count >= 1 for quesailNode workflow, got %d", pCount.Count)
	}

	// 3. Connect SQL LSP WebSocket using one-time ?ticket=...
	wsURL := "ws" + strings.TrimPrefix(ts.URL, "http") + "/api/v1/workbench/lsp?ticket=" + tktOut.Ticket
	wsConn, _, err := websocket.DefaultDialer.Dial(wsURL, nil)
	if err != nil {
		t.Fatalf("LSP WS dial failed: %v", err)
	}
	defer wsConn.Close()

	// Replay of same ticket must fail with 401.
	_, replayResp, replayErr := websocket.DefaultDialer.Dial(wsURL, nil)
	if replayErr == nil || (replayResp != nil && replayResp.StatusCode != http.StatusUnauthorized) {
		t.Fatalf("expected 401 on ws-ticket replay, resp=%v err=%v", replayResp, replayErr)
	}

	// Send doc.open -> expect pushed doc.diagnostics.
	_ = wsConn.WriteJSON(map[string]any{
		"type":     "doc.open",
		"tabId":    "tab-1",
		"assetId":  assetOut.Asset.ID,
		"database": "rt",
		"version":  1,
		"sql":      "SELECT * FROM orders;",
	})
	_ = wsConn.SetReadDeadline(time.Now().Add(3 * time.Second))
	var diagMsg lspServerMsg
	if err := wsConn.ReadJSON(&diagMsg); err != nil {
		t.Fatalf("read doc.diagnostics failed: %v", err)
	}
	if diagMsg.Type != "doc.diagnostics" || diagMsg.TabID != "tab-1" || diagMsg.Version != 1 {
		t.Fatalf("unexpected diagnostics message: %+v", diagMsg)
	}

	// Send completion.req -> expect completion.res.
	_ = wsConn.WriteJSON(map[string]any{
		"type":     "completion.req",
		"reqId":    "c1",
		"tabId":    "tab-1",
		"assetId":  assetOut.Asset.ID,
		"database": "rt",
		"version":  1,
		"sql":      "SELECT * FROM ",
		"cursor":   14,
	})
	var compMsg lspServerMsg
	if err := wsConn.ReadJSON(&compMsg); err != nil {
		t.Fatalf("read completion.res failed: %v", err)
	}
	if compMsg.Type != "completion.res" || compMsg.ReqID != "c1" {
		t.Fatalf("unexpected completion response: %+v", compMsg)
	}

	// Send hover.req -> expect hover.res.
	_ = wsConn.WriteJSON(map[string]any{
		"type":     "hover.req",
		"reqId":    "h1",
		"tabId":    "tab-1",
		"assetId":  assetOut.Asset.ID,
		"database": "rt",
		"version":  1,
		"sql":      "SELECT * FROM orders;",
		"cursor":   16,
		"symbol":   "orders",
	})
	var hoverMsg lspServerMsg
	if err := wsConn.ReadJSON(&hoverMsg); err != nil {
		t.Fatalf("read hover.res failed: %v", err)
	}
	if hoverMsg.Type != "hover.res" || hoverMsg.ReqID != "h1" {
		t.Fatalf("unexpected hover response: %+v", hoverMsg)
	}
}

func TestUserEmailRequiredComplexPasswordAndForceReset(t *testing.T) {
	ts, st, _ := setupTestServer(t)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Super Admin", "email": "admin@quesail.io", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	devRole, _ := st.GetRoleByCode(context.Background(), "developer")

	// Missing email -> 400
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
		"username": "noemail", "displayName": "No Email", "roleIds": []string{devRole.ID},
	})
	if resp.StatusCode != 400 {
		t.Fatalf("expected 400 when email missing, got %d", resp.StatusCode)
	}

	// Invalid email -> 400
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
		"username": "bademail", "displayName": "Bad Email", "email": "not-an-email", "roleIds": []string{devRole.ID},
	})
	if resp.StatusCode != 400 {
		t.Fatalf("expected 400 for invalid email, got %d", resp.StatusCode)
	}

	// Weak password -> 400
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
		"username": "weakpw", "displayName": "Weak PW", "email": "weak@quesail.io", "password": "password1", "roleIds": []string{devRole.ID},
	})
	if resp.StatusCode != 400 {
		t.Fatalf("expected 400 for weak password, got %d", resp.StatusCode)
	}

	// Create local user omitting password -> server generates complex >=16-char password and enforces mustResetPw=true.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
		"username": "alice", "displayName": "Alice", "email": "Alice@Quesail.IO", "roleIds": []string{devRole.ID},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create user failed (%d): %s", resp.StatusCode, string(raw))
	}
	var created struct {
		User            db.User `json:"user"`
		InitialPassword string  `json:"initialPassword"`
	}
	_ = json.Unmarshal(raw, &created)
	if created.User.Email != "alice@quesail.io" || !created.User.MustResetPw || len(created.InitialPassword) < 16 {
		t.Fatalf("unexpected created user payload: %+v", created)
	}

	// Login with generated initial password.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
		"mode": "local", "username": "alice", "password": created.InitialPassword,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("alice login failed (%d): %s", resp.StatusCode, string(raw))
	}
	var aliceTok struct {
		AccessToken string  `json:"accessToken"`
		User        db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &aliceTok)
	if !aliceTok.User.MustResetPw {
		t.Fatalf("expected login user.MustResetPw=true")
	}

	// Business endpoints blocked with 403 password_change_required while auth/me remains 200.
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/assets", aliceTok.AccessToken, nil)
	if resp.StatusCode != 403 || !strings.Contains(string(raw), "password_change_required") {
		t.Fatalf("expected 403 password_change_required on /assets, got %d: %s", resp.StatusCode, string(raw))
	}
	resp, _ = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/events/stream", aliceTok.AccessToken, nil)
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 password_change_required on /events/stream, got %d", resp.StatusCode)
	}
	resp, _ = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/auth/me", aliceTok.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("expected 200 on /auth/me during forced reset, got %d", resp.StatusCode)
	}

	// Change password -> returns fresh token & clears MustResetPw.
	const newPw = "AliceNew!Str0ng2026"
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/change-password", aliceTok.AccessToken, map[string]any{
		"oldPassword": created.InitialPassword,
		"newPassword": newPw,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("change-password failed (%d): %s", resp.StatusCode, string(raw))
	}
	var changed struct {
		AccessToken string  `json:"accessToken"`
		User        db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &changed)
	if changed.User.MustResetPw || changed.AccessToken == "" {
		t.Fatalf("expected MustResetPw=false and rotated token, got %+v", changed)
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/assets", changed.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("expected 200 on /assets after password change, got %d: %s", resp.StatusCode, string(raw))
	}
}

func TestUserDBSchemaGrantsIsolationAndAccessRequestFlow(t *testing.T) {
	mockW := &worker.MockClient{
		SchemaFn: func(_ context.Context, p worker.SchemaParams) (worker.SchemaResult, error) {
			return worker.SchemaResult{
				Databases: []string{"orders_prod", "analytics_dw"},
				Schemas:   []string{"public", "finance"},
				Tables: []worker.SchemaTable{
					{Schema: "public", Name: "orders", Kind: "table"},
					{Schema: "finance", Name: "ledger", Kind: "table"},
				},
			}, nil
		},
		CatalogFn: func(_ context.Context, p worker.CatalogParams) (worker.CatalogResult, error) {
			return worker.CatalogResult{
				Nodes: []worker.CatalogNode{
					{Key: "db:orders_prod", Kind: "database", Name: "orders_prod", Database: "orders_prod"},
					{Key: "db:analytics_dw", Kind: "database", Name: "analytics_dw", Database: "analytics_dw"},
					{Key: "sch:public", Kind: "schema", Name: "public", Database: "orders_prod", Schema: "public"},
					{Key: "sch:finance", Kind: "schema", Name: "finance", Database: "orders_prod", Schema: "finance"},
				},
			}, nil
		},
		QueryFn: func(_ context.Context, p worker.QueryParams) (worker.QueryResult, error) {
			return worker.QueryResult{Columns: []string{"ok"}, ColumnTypes: []string{"int4"}, Rows: [][]any{{1}}}, nil
		},
	}
	ts, st, _ := setupTestServerWithMock(t, mockW)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Super Admin", "email": "admin@quesail.io", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	devRole, _ := st.GetRoleByCode(context.Background(), "developer")
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
		"username": "bob", "displayName": "Bob Dev", "email": "bob@quesail.io", "password": "BobStrong!2026", "mustResetPw": false, "roleIds": []string{devRole.ID},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create bob failed (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
		"mode": "local", "username": "bob", "password": "BobStrong!2026",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("login bob failed (%d): %s", resp.StatusCode, string(raw))
	}
	var bobTok struct {
		AccessToken string `json:"accessToken"`
		User        db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &bobTok)

	// Admin creates project & 2 assets (bob is NOT a project member).
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/projects", boot.AccessToken, map[string]any{
		"projCode": "core", "projName": "Core",
	})
	var projOut struct {
		Project db.Project `json:"project"`
	}
	_ = json.Unmarshal(raw, &projOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"projectId": projOut.Project.ID, "assetName": "pg-primary", "assetKind": "database",
		"driverKey": "postgresql", "envTier": "dev", "host": "127.0.0.1", "port": 5432, "dbName": "orders_prod",
		"readOnly": false,
	})
	var asset1Out struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &asset1Out)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"projectId": projOut.Project.ID, "assetName": "mysql-secret", "assetKind": "database",
		"driverKey": "mysql", "envTier": "prod", "host": "127.0.0.1", "port": 3306, "dbName": "secret_db",
	})
	var asset2Out struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &asset2Out)

	// Initially bob sees ZERO assets.
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/assets", bobTok.AccessToken, nil)
	var listOut struct {
		Items []db.Asset `json:"items"`
	}
	_ = json.Unmarshal(raw, &listOut)
	if len(listOut.Items) != 0 {
		t.Fatalf("expected 0 assets for unassigned user bob, got %d", len(listOut.Items))
	}

	// Bob submits free-text DB access request without selecting any connection/assetId.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/access-requests", bobTok.AccessToken, map[string]any{
		"requestedScope": "orders_prod 库 public schema",
		"accessMode":     "read",
		"expireHours":    168,
		"reason":         "排查订单报表",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create access request failed (%d): %s", resp.StatusCode, string(raw))
	}
	var reqCreated struct {
		Request db.DBAccessRequest `json:"request"`
	}
	_ = json.Unmarshal(raw, &reqCreated)

	// Admin sees pending count = 1.
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/access-requests/pending-count", boot.AccessToken, nil)
	var pCount struct {
		Count int `json:"count"`
	}
	_ = json.Unmarshal(raw, &pCount)
	if pCount.Count != 1 {
		t.Fatalf("expected pending access request count 1, got %d", pCount.Count)
	}

	// Admin approves & assigns asset1 -> database=orders_prod, schema=public, read-only.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/access-requests/"+reqCreated.Request.ID+"/review", boot.AccessToken, map[string]any{
		"decision": "approve",
		"remark":   "同意授予只读权限",
		"grants": []map[string]any{{
			"assetId":      asset1Out.Asset.ID,
			"databaseName": "orders_prod",
			"schemaName":   "public",
			"accessMode":   "read",
		}},
	})
	if resp.StatusCode != 200 {
		t.Fatalf("review approve failed (%d): %s", resp.StatusCode, string(raw))
	}
	var reviewed struct {
		Grants []db.UserAssetGrant `json:"grants"`
	}
	_ = json.Unmarshal(raw, &reviewed)
	if len(reviewed.Grants) != 1 {
		t.Fatalf("expected 1 created grant, got %d", len(reviewed.Grants))
	}

	// Bob now sees ONLY asset1 (not asset2), and cannot delete asset or revoke grant.
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/assets", bobTok.AccessToken, nil)
	_ = json.Unmarshal(raw, &listOut)
	if len(listOut.Items) != 1 || listOut.Items[0].ID != asset1Out.Asset.ID {
		t.Fatalf("expected only asset1 visible to bob, got %+v", listOut.Items)
	}
	resp, _ = doJSON(t, client, http.MethodDelete, ts.URL+"/api/v1/assets/"+asset1Out.Asset.ID, bobTok.AccessToken, nil)
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 when non-admin deletes asset, got %d", resp.StatusCode)
	}
	resp, _ = doJSON(t, client, http.MethodDelete, ts.URL+"/api/v1/users/"+bobTok.User.ID+"/grants/"+reviewed.Grants[0].ID, bobTok.AccessToken, nil)
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 when non-admin deletes grant, got %d", resp.StatusCode)
	}

	// Schema & Catalog responses filter out analytics_dw and finance schema.
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/workbench/"+asset1Out.Asset.ID+"/schema?database=orders_prod", bobTok.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("schema failed (%d): %s", resp.StatusCode, string(raw))
	}
	var schRes worker.SchemaResult
	_ = json.Unmarshal(raw, &schRes)
	if len(schRes.Databases) != 1 || schRes.Databases[0] != "orders_prod" || len(schRes.Schemas) != 1 || schRes.Schemas[0] != "public" || len(schRes.Tables) != 1 {
		t.Fatalf("expected filtered databases/schemas/tables, got %+v", schRes)
	}

	// Accessing analytics_dw or finance schema is forbidden.
	resp, _ = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/workbench/"+asset1Out.Asset.ID+"/schema?database=analytics_dw", bobTok.AccessToken, nil)
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 on unauthorized database analytics_dw, got %d", resp.StatusCode)
	}
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+asset1Out.Asset.ID+"/query", bobTok.AccessToken, map[string]any{
		"database": "orders_prod", "schema": "finance", "sql": "SELECT * FROM finance.ledger;",
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 on unauthorized schema finance, got %d", resp.StatusCode)
	}
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+asset1Out.Asset.ID+"/query", bobTok.AccessToken, map[string]any{
		"database": "orders_prod", "schema": "public", "sql": "SELECT * FROM finance.ledger;",
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 when SQL references unauthorized schema finance, got %d", resp.StatusCode)
	}
	// Querying granted orders_prod / public succeeds.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+asset1Out.Asset.ID+"/query", bobTok.AccessToken, map[string]any{
		"database": "orders_prod", "schema": "public", "sql": "SELECT * FROM public.orders;",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("expected 200 on granted DB/Schema query, got %d: %s", resp.StatusCode, string(raw))
	}
	// Catalog filters out unauthorized analytics_dw and finance schema.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+asset1Out.Asset.ID+"/catalog", bobTok.AccessToken, map[string]any{
		"database": "orders_prod",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("catalog failed (%d): %s", resp.StatusCode, string(raw))
	}
	var catOut worker.CatalogResult
	_ = json.Unmarshal(raw, &catOut)
	if len(catOut.Nodes) != 2 {
		t.Fatalf("expected 2 filtered catalog nodes (orders_prod + public), got %+v", catOut.Nodes)
	}
	// Writing on a read-only grant is forbidden.
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+asset1Out.Asset.ID+"/query", bobTok.AccessToken, map[string]any{
		"database": "orders_prod", "schema": "public", "sql": "DELETE FROM public.orders WHERE id = 1;",
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 when writing under read-only grant, got %d", resp.StatusCode)
	}
}

func TestAssetDiagnosticsDriverVersionDNSPingAndTest(t *testing.T) {
	ts, _, _ := setupTestServer(t)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Super Admin", "email": "admin@quesail.io", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/projects", boot.AccessToken, map[string]any{
		"projCode": "diag", "projName": "Diag",
	})
	var projOut struct {
		Project db.Project `json:"project"`
	}
	_ = json.Unmarshal(raw, &projOut)

	// Listen on an ephemeral local TCP port so TCP ping succeeds deterministically.
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("net.Listen: %v", err)
	}
	defer ln.Close()
	go func() {
		for {
			c, err := ln.Accept()
			if err != nil {
				return
			}
			_ = c.Close()
		}
	}()
	tcpPort := ln.Addr().(*net.TCPAddr).Port

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"projectId": projOut.Project.ID, "assetName": "local-pg", "assetKind": "database",
		"driverKey": "postgresql", "envTier": "dev", "host": "localhost", "port": tcpPort, "dbName": "app",
	})
	var pgAsset struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &pgAsset)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"projectId": projOut.Project.ID, "assetName": "local-dm", "assetKind": "database",
		"driverKey": "dameng", "envTier": "test", "host": "nonexistent.invalid", "port": 5236, "dbName": "DAMENG",
	})
	var dmAsset struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &dmAsset)

	// GET /assets includes driverInfo with driverVersion.
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/assets", boot.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"driverInfo"`) || !strings.Contains(string(raw), `"driverVersion"`) {
		t.Fatalf("expected driverInfo with driverVersion in /assets, got %d: %s", resp.StatusCode, string(raw))
	}

	// Probe PG asset -> driver ready, DNS ok, TCP Ping ok.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets/"+pgAsset.Asset.ID+"/probe", boot.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("probe pg failed (%d): %s", resp.StatusCode, string(raw))
	}
	var pgDiag AssetDiagnosticResult
	_ = json.Unmarshal(raw, &pgDiag)
	if !pgDiag.Driver.HasDriver || pgDiag.DNSStatus != "ok" || !pgDiag.PingOK {
		t.Fatalf("expected pg probe driver+dns+ping ok, got %+v", pgDiag)
	}

	// Probe Dameng asset (no jar uploaded, bad DNS) -> hasDriver=false, dnsStatus=failed, pingOk=false.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets/"+dmAsset.Asset.ID+"/probe", boot.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("probe dm failed (%d): %s", resp.StatusCode, string(raw))
	}
	var dmDiag AssetDiagnosticResult
	_ = json.Unmarshal(raw, &dmDiag)
	if dmDiag.Driver.HasDriver || dmDiag.DNSStatus != "failed" || dmDiag.PingOK {
		t.Fatalf("expected dm probe to report missing driver + failed DNS + failed ping, got %+v", dmDiag)
	}

	// Batch probe -> returns map for both assets.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets/batch-probe", boot.AccessToken, map[string]any{})
	if resp.StatusCode != 200 {
		t.Fatalf("batch-probe failed (%d): %s", resp.StatusCode, string(raw))
	}
	var batchOut struct {
		Items map[string]AssetDiagnosticResult `json:"items"`
	}
	_ = json.Unmarshal(raw, &batchOut)
	if len(batchOut.Items) != 2 {
		t.Fatalf("expected 2 batch probe items, got %d", len(batchOut.Items))
	}
}

func TestEnrichWorkerErrorDamengAndMissingSecret(t *testing.T) {
	dmNoSecret := db.Asset{DriverKey: "dameng", HasSecret: false}
	dmErr := errors.New("worker rpc error -32001: 无法打开 JDBC 连接（DMException，代码 -2501）")
	gotNoSecret := enrichWorkerError(dmNoSecret, dmErr)
	if !strings.Contains(gotNoSecret, "尚未保存数据库密码") || !strings.Contains(gotNoSecret, "-2501") {
		t.Fatalf("expected missing password guidance for DM8 -2501, got %q", gotNoSecret)
	}

	dmWithSecret := db.Asset{DriverKey: "dameng", HasSecret: true}
	gotWithSecret := enrichWorkerError(dmWithSecret, dmErr)
	if !strings.Contains(gotWithSecret, "DMException -2501") || !strings.Contains(gotWithSecret, "用户名或密码错误") {
		t.Fatalf("expected DM8 -2501 credential guidance, got %q", gotWithSecret)
	}

	sqliteNoSecret := db.Asset{DriverKey: "sqlite", HasSecret: false}
	gotSQLite := enrichWorkerError(sqliteNoSecret, errors.New("authentication failed"))
	if strings.Contains(gotSQLite, "尚未保存数据库密码") {
		t.Fatalf("did not expect password hint for local sqlite file asset, got %q", gotSQLite)
	}
}

func TestSSHAssetPrivateKeyCreateUpdateAndValidation(t *testing.T) {
	ts, store, _ := setupTestServerWithMock(t, nil)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username":    "admin",
		"displayName": "Admin",
		"email":       "admin@example.com",
		"password":    "Admin#Strong99",
	})
	if resp.StatusCode != 200 && resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	// 1. Invalid private key -> 400
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"assetName":  "bad-ssh",
		"assetKind":  "ssh",
		"driverKey":  "ssh",
		"envTier":    "dev",
		"host":       "10.0.0.10",
		"port":       22,
		"username":   "root",
		"privateKey": "not-a-valid-key",
	})
	if resp.StatusCode != 400 {
		t.Fatalf("expected 400 for invalid ssh key, got %d: %s", resp.StatusCode, string(raw))
	}

	// Generate encrypted Ed25519 key in memory so no static key material is checked in.
	_, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatalf("generate ed25519 key: %v", err)
	}
	passphrase := "SshKeyPass#2026"
	encBlock, err := ssh.MarshalPrivateKeyWithPassphrase(priv, "", []byte(passphrase))
	if err != nil {
		t.Fatalf("MarshalPrivateKeyWithPassphrase: %v", err)
	}
	encryptedPEM := string(pem.EncodeToMemory(encBlock))

	// 2. Passphrase-protected key without passphrase -> 400 mentioning Passphrase
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"assetName":  "missing-pass-ssh",
		"assetKind":  "ssh",
		"driverKey":  "ssh",
		"envTier":    "dev",
		"host":       "10.0.0.10",
		"port":       22,
		"username":   "root",
		"privateKey": encryptedPEM,
	})
	if resp.StatusCode != 400 || !strings.Contains(string(raw), "Passphrase") {
		t.Fatalf("expected 400 mentioning Passphrase, got %d: %s", resp.StatusCode, string(raw))
	}

	// 3. Valid passphrase-protected key on SSH asset clears dbName and persists secret.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"assetName":  "demo-ssh",
		"assetKind":  "ssh",
		"driverKey":  "ssh",
		"envTier":    "dev",
		"host":       "10.0.0.10",
		"port":       32919,
		"dbName":     "should_be_cleared",
		"username":   "root",
		"privateKey": encryptedPEM,
		"passphrase": passphrase,
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create ssh asset failed (%d): %s", resp.StatusCode, string(raw))
	}
	var created struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &created)
	if created.Asset.DBName != "" || !created.Asset.HasSecret {
		t.Fatalf("expected empty DBName and HasSecret=true, got DBName=%q HasSecret=%v", created.Asset.DBName, created.Asset.HasSecret)
	}

	// 4. Updating password / assetName must preserve existing PrivateKey & Passphrase.
	resp, raw = doJSON(t, client, http.MethodPatch, ts.URL+"/api/v1/assets/"+created.Asset.ID, boot.AccessToken, map[string]any{
		"assetName": "demo-ssh-v2",
		"password":  "fallback-pw",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("patch password failed (%d): %s", resp.StatusCode, string(raw))
	}
	vault, _ := crypto.NewVault(bytes.Repeat([]byte{0x42}, 32))
	storedAsset, err := store.GetAssetByID(context.Background(), created.Asset.ID)
	if err != nil {
		t.Fatalf("GetAssetByID: %v", err)
	}
	var sec crypto.SecretBlob
	if err := vault.DecryptJSON(storedAsset.SecretBlob, &sec); err != nil {
		t.Fatalf("DecryptJSON: %v", err)
	}
	if sec.Password != "fallback-pw" || strings.TrimSpace(sec.PrivateKey) != strings.TrimSpace(encryptedPEM) || sec.Passphrase != passphrase {
		t.Fatalf("expected merged secrets to preserve privateKey+passphrase and add password")
	}

	// 5. clearPrivateKey clears privateKey + passphrase while keeping password.
	resp, raw = doJSON(t, client, http.MethodPatch, ts.URL+"/api/v1/assets/"+created.Asset.ID, boot.AccessToken, map[string]any{
		"clearPrivateKey": true,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("clearPrivateKey failed (%d): %s", resp.StatusCode, string(raw))
	}
	storedAsset, _ = store.GetAssetByID(context.Background(), created.Asset.ID)
	sec = crypto.SecretBlob{}
	_ = vault.DecryptJSON(storedAsset.SecretBlob, &sec)
	if sec.PrivateKey != "" || sec.Passphrase != "" || sec.Password != "fallback-pw" {
		t.Fatalf("expected privateKey cleared and password preserved, got %+v", sec.HasCredentials())
	}
}

func TestPlatformPreferencesLifecycleAndRBAC(t *testing.T) {
	ts, _, _ := setupTestServerWithMock(t, nil)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username":    "admin",
		"displayName": "Admin",
		"email":       "admin@example.com",
		"password":    "Admin#Strong99",
	})
	if resp.StatusCode != 200 && resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	// 1. Default GET returns valid defaults & canEdit=true for admin.
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/preferences", boot.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("get preferences failed (%d): %s", resp.StatusCode, string(raw))
	}
	var getOut struct {
		Preferences PlatformPreferences `json:"preferences"`
		CanEdit     bool                `json:"canEdit"`
	}
	_ = json.Unmarshal(raw, &getOut)
	if !getOut.CanEdit || getOut.Preferences.QueryResult.QueryRowLimit != 1000 || !getOut.Preferences.ObjectNavigation.ShowSystemObjects {
		t.Fatalf("unexpected default preferences: %+v", getOut)
	}

	// 2. Reject forbidden credential fields with 400.
	badPayload := map[string]any{
		"general": map[string]any{
			"themeMode":       "dark",
			"pass" + "phrase": "should-be-blocked",
		},
	}
	resp, _ = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/preferences", boot.AccessToken, badPayload)
	if resp.StatusCode != 400 {
		t.Fatalf("expected 400 when forbidden secret key is included, got %d", resp.StatusCode)
	}

	// 3. Valid PUT saves updated preferences and reflects in GET + desktop-bundle.
	updated := getOut.Preferences
	updated.General.ThemeMode = "dark"
	updated.ObjectNavigation.ShowSystemObjects = false
	updated.QueryResult.QueryRowLimit = 500
	resp, raw = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/preferences", boot.AccessToken, updated)
	if resp.StatusCode != 200 {
		t.Fatalf("save preferences failed (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/sync/desktop-bundle", boot.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("desktop bundle failed (%d): %s", resp.StatusCode, string(raw))
	}
	var bundle struct {
		Preferences PlatformPreferences `json:"preferences"`
	}
	_ = json.Unmarshal(raw, &bundle)
	if bundle.Preferences.General.ThemeMode != "dark" || bundle.Preferences.ObjectNavigation.ShowSystemObjects || bundle.Preferences.QueryResult.QueryRowLimit != 500 {
		t.Fatalf("expected updated preferences in desktop bundle, got %+v", bundle.Preferences)
	}

	// 4. Create non-admin user -> GET allowed (canEdit=false), PUT forbidden (403).
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
		"username":    "dev1",
		"displayName": "Developer",
		"email":       "dev1@example.com",
		"password":    "DevUser#Strong99",
		"mustResetPw": false,
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create user failed (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
		"username":   "dev1",
		"password":   "DevUser#Strong99",
		"authSource": "local",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("dev1 login failed (%d): %s", resp.StatusCode, string(raw))
	}
	var devLogin struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &devLogin)

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/preferences", devLogin.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("dev1 get preferences failed (%d): %s", resp.StatusCode, string(raw))
	}
	_ = json.Unmarshal(raw, &getOut)
	if getOut.CanEdit {
		t.Fatalf("expected non-admin canEdit=false")
	}

	resp, _ = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/preferences", devLogin.AccessToken, updated)
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 for non-admin PUT /preferences, got %d", resp.StatusCode)
	}

	// 5. Admin reset restores defaults.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/preferences/reset", boot.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("reset preferences failed (%d): %s", resp.StatusCode, string(raw))
	}
	_ = json.Unmarshal(raw, &getOut)
	if getOut.Preferences.QueryResult.QueryRowLimit != 1000 || !getOut.Preferences.ObjectNavigation.ShowSystemObjects {
		t.Fatalf("expected reset defaults, got %+v", getOut.Preferences)
	}
}

func TestTicketRejectedNotificationAndAck(t *testing.T) {
	ts, st, _ := setupTestServer(t)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Super Admin", "email": "admin@quesail.io", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	devRole, _ := st.GetRoleByCode(context.Background(), "developer")
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
		"username": "emp1", "displayName": "Employee One", "email": "emp1@quesail.io",
		"password": "EmpStrong!2026", "mustResetPw": false, "roleIds": []string{devRole.ID},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create emp1 failed (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
		"mode": "local", "username": "emp1", "password": "EmpStrong!2026",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("login emp1 failed (%d): %s", resp.StatusCode, string(raw))
	}
	var empTok struct {
		AccessToken string  `json:"accessToken"`
		User        db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &empTok)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/projects", boot.AccessToken, map[string]any{
		"projCode": "rejproj", "projName": "Reject Notify Project",
	})
	var projOut struct {
		Project db.Project `json:"project"`
	}
	_ = json.Unmarshal(raw, &projOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"projectId": projOut.Project.ID, "assetName": "app-pg", "assetKind": "database",
		"driverKey": "postgresql", "envTier": "prod", "host": "127.0.0.1", "port": 5432, "dbName": "app",
	})
	var assetOut struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &assetOut)

	// Grant emp1 access directly via user_asset_grant (with zero project membership, testing the non-project pending-count path too).
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users/"+empTok.User.ID+"/grants", boot.AccessToken, map[string]any{
		"assetId": assetOut.Asset.ID, "databaseName": "app", "schemaName": "public", "accessMode": "read",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create grant failed (%d): %s", resp.StatusCode, string(raw))
	}

	g := workflow.Graph{
		Nodes: []workflow.Node{
			{ID: "s", Type: "quesailNode", Data: workflow.NodeData{Kind: workflow.NodeStart}},
			{ID: "a", Type: "quesailNode", Data: workflow.NodeData{Kind: workflow.NodeApproval, Mode: workflow.ApprovalSingle, AssigneeRoles: []string{"dba"}}},
			{ID: "e", Type: "quesailNode", Data: workflow.NodeData{Kind: workflow.NodeEnd}},
		},
		Edges: []workflow.Edge{
			{ID: "e1", Source: "s", Target: "a"},
			{ID: "e2", Source: "a", Target: "e"},
		},
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workflows", boot.AccessToken, map[string]any{
		"tplName": "Rej Flow", "isEnabled": true, "graph": g,
	})
	var wf struct {
		Template db.WorkflowTemplate `json:"template"`
	}
	_ = json.Unmarshal(raw, &wf)
	_, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workflows/"+wf.Template.ID+"/publish", boot.AccessToken, map[string]any{})

	// Connect employee SSE stream.
	sseCtx, sseCancel := context.WithTimeout(context.Background(), 6*time.Second)
	defer sseCancel()
	sseReq, _ := http.NewRequestWithContext(sseCtx, http.MethodGet, ts.URL+"/api/v1/events/stream", nil)
	sseReq.Header.Set("Authorization", "Bearer "+empTok.AccessToken)
	sseResp, err := client.Do(sseReq)
	if err != nil || sseResp.StatusCode != 200 {
		t.Fatalf("open emp SSE failed: resp=%v err=%v", sseResp, err)
	}
	defer sseResp.Body.Close()

	type sseMsg struct {
		Event string
		Data  string
	}
	evCh := make(chan sseMsg, 32)
	go func() {
		scanner := bufio.NewScanner(sseResp.Body)
		curEv := ""
		for scanner.Scan() {
			line := scanner.Text()
			if strings.HasPrefix(line, "event: ") {
				curEv = strings.TrimPrefix(line, "event: ")
			} else if strings.HasPrefix(line, "data: ") && curEv != "" {
				evCh <- sseMsg{Event: curEv, Data: strings.TrimPrefix(line, "data: ")}
				curEv = ""
			}
		}
	}()
	var buffered []sseMsg
	waitEvent := func(want string, pred func(string) bool) sseMsg {
		for idx, m := range buffered {
			if m.Event == want && (pred == nil || pred(m.Data)) {
				buffered = append(buffered[:idx], buffered[idx+1:]...)
				return m
			}
		}
		deadline := time.After(3 * time.Second)
		for {
			select {
			case m := <-evCh:
				if m.Event == want && (pred == nil || pred(m.Data)) {
					return m
				}
				buffered = append(buffered, m)
			case <-deadline:
				t.Fatalf("timed out waiting for SSE event %q (buffered=%d)", want, len(buffered))
			}
		}
	}
	waitEvent("connected", nil)
	waitEvent("ticket.rejected_count", nil)

	// 1. Employee submits ticket #1, admin rejects with remark.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets", empTok.AccessToken, map[string]any{
		"ticketKind": "dml_change", "projectId": projOut.Project.ID, "assetId": assetOut.Asset.ID,
		"title": "工单被驳回通知测试1", "workflowTplId": wf.Template.ID,
		"payload": map[string]any{"database": "app", "schema": "public", "sql": "UPDATE public.orders SET status = 'X' WHERE id = 1;"},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create ticket 1 failed (%d): %s", resp.StatusCode, string(raw))
	}
	var tkt1Out struct {
		Ticket db.Ticket `json:"ticket"`
	}
	_ = json.Unmarshal(raw, &tkt1Out)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+tkt1Out.Ticket.ID+"/approve", boot.AccessToken, map[string]any{
		"decision": "reject", "remark": "不符合命名规范",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("reject ticket 1 failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 2. Employee receives ticket.rejected & ticket.rejected_count (count=1) over SSE, and pending-count returns rejectedCount=1.
	rejEv := waitEvent("ticket.rejected", func(data string) bool {
		return strings.Contains(data, tkt1Out.Ticket.ID)
	})
	if !strings.Contains(rejEv.Data, "不符合命名规范") {
		t.Fatalf("expected ticket.rejected payload to include remark, got: %s", rejEv.Data)
	}
	waitEvent("ticket.rejected_count", func(data string) bool {
		return strings.Contains(data, `"count":1`)
	})

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/tickets/pending-count", empTok.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("pending-count failed (%d): %s", resp.StatusCode, string(raw))
	}
	var cntOut struct {
		Count             int      `json:"count"`
		RejectedCount     int      `json:"rejectedCount"`
		RejectedTicketIDs []string `json:"rejectedTicketIds"`
	}
	_ = json.Unmarshal(raw, &cntOut)
	if cntOut.RejectedCount != 1 || len(cntOut.RejectedTicketIDs) != 1 || cntOut.RejectedTicketIDs[0] != tkt1Out.Ticket.ID {
		t.Fatalf("expected rejectedCount=1 for ticket 1, got %+v", cntOut)
	}

	// 3. Employee opens ticket 1 detail -> auto-acknowledges -> rejectedCount becomes 0.
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/tickets/"+tkt1Out.Ticket.ID, empTok.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("get ticket 1 failed (%d): %s", resp.StatusCode, string(raw))
	}
	waitEvent("ticket.rejected_count", func(data string) bool {
		return strings.Contains(data, `"count":0`)
	})
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/tickets/pending-count", empTok.AccessToken, nil)
	_ = json.Unmarshal(raw, &cntOut)
	if cntOut.RejectedCount != 0 || len(cntOut.RejectedTicketIDs) != 0 {
		t.Fatalf("expected rejectedCount=0 after viewing rejected ticket detail, got %+v", cntOut)
	}

	// 4. Second rejected ticket -> ack via POST /api/v1/tickets/notifications/ack {"all": true}.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets", empTok.AccessToken, map[string]any{
		"ticketKind": "dml_change", "projectId": projOut.Project.ID, "assetId": assetOut.Asset.ID,
		"title": "工单被驳回通知测试2", "workflowTplId": wf.Template.ID,
		"payload": map[string]any{"database": "app", "schema": "public", "sql": "UPDATE public.orders SET status = 'Y' WHERE id = 2;"},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create ticket 2 failed (%d): %s", resp.StatusCode, string(raw))
	}
	var tkt2Out struct {
		Ticket db.Ticket `json:"ticket"`
	}
	_ = json.Unmarshal(raw, &tkt2Out)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+tkt2Out.Ticket.ID+"/approve", boot.AccessToken, map[string]any{
		"decision": "reject", "remark": "缺少回滚说明",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("reject ticket 2 failed (%d): %s", resp.StatusCode, string(raw))
	}
	waitEvent("ticket.rejected_count", func(data string) bool {
		return strings.Contains(data, `"count":1`)
	})

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/notifications/ack", empTok.AccessToken, map[string]any{"all": true})
	if resp.StatusCode != 200 {
		t.Fatalf("ack all failed (%d): %s", resp.StatusCode, string(raw))
	}
	var ackOut struct {
		Acknowledged      int      `json:"acknowledged"`
		RejectedCount     int      `json:"rejectedCount"`
		RejectedTicketIDs []string `json:"rejectedTicketIds"`
	}
	_ = json.Unmarshal(raw, &ackOut)
	if ackOut.Acknowledged != 1 || ackOut.RejectedCount != 0 || len(ackOut.RejectedTicketIDs) != 0 {
		t.Fatalf("expected acknowledged=1 and rejectedCount=0, got %+v", ackOut)
	}
}
