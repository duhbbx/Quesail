package httpapi

import (
	"bytes"
	"context"
	"database/sql"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	_ "modernc.org/sqlite"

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

func setupSuiteServer(t *testing.T, mockW *worker.MockClient) (*httptest.Server, *Server, *db.Store) {
	t.Helper()
	ctx := context.Background()
	tmp := t.TempDir()
	st, err := db.Open(ctx, "sqlite", filepath.Join(tmp, "suite.db"))
	if err != nil {
		t.Fatalf("db.Open: %v", err)
	}
	t.Cleanup(func() { _ = st.Close() })

	vault, _ := crypto.NewVault(bytes.Repeat([]byte{0x55}, 32))
	recStore, _ := recording.NewLocalFSStorage(filepath.Join(tmp, "recs"))
	cfg := config.Default()
	auditSvc := audit.NewService(st)
	authSvc := auth.NewService(st, []byte("suite-jwt-secret-key-0123456789ab"), 15*time.Minute, 24*time.Hour, 5, time.Minute)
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
		DataDir:    tmp,
	})
	t.Cleanup(srv.Close)
	ts := httptest.NewServer(srv.Handler())
	t.Cleanup(ts.Close)
	return ts, srv, st
}

func TestSuiteGroups1To5EndToEnd(t *testing.T) {
	mockW := &worker.MockClient{
		SymbolInfoFn: func(_ context.Context, p worker.SymbolInfoParams) (worker.SymbolInfoResult, error) {
			return worker.SymbolInfoResult{
				Found:     true,
				Kind:      "table",
				Schema:    "public",
				Name:      "orders",
				TableName: "orders",
				Detail:    "public.orders",
				Comment:   "Customer orders",
				Columns: []worker.SymbolColumn{
					{Name: "id", Type: "BIGINT", PrimaryKey: true},
					{Name: "mobile_phone", Type: "VARCHAR(32)"},
				},
				From: 14,
				To:   20,
			}, nil
		},
		OptimizeSQLFn: func(_ context.Context, p worker.OptimizeSQLParams) (worker.OptimizeSQLResult, error) {
			return worker.OptimizeSQLResult{
				OK:           true,
				ElapsedMs:    3,
				BaselineCost: 120.5,
				BestCost:     18.2,
				RulesApplied: []string{"index_pushdown"},
				Advice:       []worker.OptimizeAdvice{{Title: "Add index", Detail: "CREATE INDEX idx_orders_uid ON orders(user_id)", Line: 1}},
				PlanReport:   "Index Scan on orders",
				Diagnostics:  []worker.SQLDiagnostic{},
			}, nil
		},
		ConvertSQLFn: func(_ context.Context, p worker.ConvertSQLParams) (worker.ConvertSQLResult, error) {
			return worker.ConvertSQLResult{
				OK:              true,
				TargetValidated: true,
				SourceDialect:   p.SourceDriver,
				TargetDialect:   p.TargetDriver,
				ConvertedSQL:    "SELECT id FROM orders LIMIT 10;",
				Notes:           []string{"Converted ROWNUM to LIMIT"},
				Changes:         []worker.ConversionChange{{Statement: 1, Before: p.SQL, After: "SELECT id FROM orders LIMIT 10;"}},
				Diagnostics:     []worker.SQLDiagnostic{},
			}, nil
		},
		SchemaFn: func(_ context.Context, p worker.SchemaParams) (worker.SchemaResult, error) {
			return worker.SchemaResult{
				Databases: []string{"app"},
				Schemas:   []string{"public"},
				Tables: []worker.SchemaTable{
					{Schema: "public", Name: "orders", Kind: "table"},
					{Schema: "public", Name: "v_order_summary", Kind: "view"},
				},
			}, nil
		},
		CatalogFn: func(_ context.Context, p worker.CatalogParams) (worker.CatalogResult, error) {
			return worker.CatalogResult{
				ServerVersion: "16.2",
				Nodes: []worker.CatalogNode{
					{Kind: "view", Name: "v_order_summary", Database: "app", Schema: "public", Object: "v_order_summary"},
					{Kind: "function", Name: "fn_calc_total", Database: "app", Schema: "public", Object: "fn_calc_total"},
				},
			}, nil
		},
		ObjectSourceFn: func(_ context.Context, p worker.ObjectSourceParams) (worker.ObjectSourceResult, error) {
			if p.Node.Name == "v_order_summary" {
				return worker.ObjectSourceResult{
					Exists: true, Kind: "view", Name: "v_order_summary", Schema: "public",
					SQL: "CREATE VIEW public.v_order_summary AS SELECT id FROM public.orders;",
				}, nil
			}
			return worker.ObjectSourceResult{
				Exists: true, Kind: "function", Name: "fn_calc_total", Schema: "public",
				SQL: "CREATE FUNCTION fn_calc_total() RETURNS INT AS $$ SELECT count(*) FROM v_order_summary; $$ LANGUAGE SQL;",
			}, nil
		},
		QueryFn: func(_ context.Context, p worker.QueryParams) (worker.QueryResult, error) {
			if p.TicketExec {
				return worker.QueryResult{AffectedRows: 1, ElapsedMs: 5}, nil
			}
			return worker.QueryResult{
				Columns:     []string{"id", "mobile_phone"},
				ColumnTypes: []string{"BIGINT", "VARCHAR"},
				Rows:        [][]any{{101, "13912345678"}, {102, "13887654321"}},
				ElapsedMs:   6,
			}, nil
		},
	}

	ts, srv, st := setupSuiteServer(t, mockW)
	client := ts.Client()

	// Bootstrap admin & create developer user + project + assets.
	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Super Admin", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap (%d): %s", resp.StatusCode, string(raw))
	}
	var adminAuth struct {
		AccessToken string  `json:"accessToken"`
		User        db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &adminAuth)

	roles, _ := st.ListRoles(context.Background())
	var devRoleID string
	for _, r := range roles {
		if r.RoleCode == "developer" {
			devRoleID = r.ID
		}
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", adminAuth.AccessToken, map[string]any{
		"username": "dev1", "displayName": "Dev 1", "email": "dev1@suite.test", "password": "DevPass123!", "mustResetPw": false, "roleIds": []string{devRoleID},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create dev1 (%d): %s", resp.StatusCode, string(raw))
	}
	var devUser struct {
		User db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &devUser)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/projects", adminAuth.AccessToken, map[string]any{
		"projCode": "suite", "projName": "Suite Project",
		"members": []map[string]any{{"userId": devUser.User.ID, "isOwner": false}},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create project (%d): %s", resp.StatusCode, string(raw))
	}
	var projOut struct {
		Project db.Project `json:"project"`
	}
	_ = json.Unmarshal(raw, &projOut)

	// DB asset (dev) and Prod SSH asset + ZK asset.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", adminAuth.AccessToken, map[string]any{
		"projectId": projOut.Project.ID, "assetName": "pg-dev", "assetKind": "database",
		"driverKey": "postgresql", "envTier": "dev", "host": "127.0.0.1", "port": 5432,
		"dbName": "app", "username": "app", "password": "SuperSecretDBPassword!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create db asset (%d): %s", resp.StatusCode, string(raw))
	}
	var dbAssetOut struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &dbAssetOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", adminAuth.AccessToken, map[string]any{
		"projectId": projOut.Project.ID, "assetName": "prod-host-1", "assetKind": "ssh",
		"driverKey": "ssh", "envTier": "prod", "host": "127.0.0.1", "port": 22222,
		"username": "ops", "password": "SuperSecretSSHPassword!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create ssh asset (%d): %s", resp.StatusCode, string(raw))
	}
	var sshAssetOut struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &sshAssetOut)

	// Login as dev1 (which has Layer 4 PII masking rules).
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
		"mode": "local", "username": "dev1", "password": "DevPass123!",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("dev1 login (%d): %s", resp.StatusCode, string(raw))
	}
	var devAuth struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &devAuth)

	// ---- Group 1: symbol-info, optimize-sql, convert-sql, dependencies ----
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+dbAssetOut.Asset.ID+"/symbol-info", devAuth.AccessToken, map[string]any{
		"sql": "SELECT * FROM orders", "cursor": 16, "symbol": "orders",
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"found":true`) || !strings.Contains(string(raw), `"orders"`) {
		t.Fatalf("symbol-info failed (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+dbAssetOut.Asset.ID+"/optimize-sql", devAuth.AccessToken, map[string]any{
		"sql": "SELECT * FROM orders WHERE user_id = 1;",
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"bestCost":18.2`) || !strings.Contains(string(raw), `"index_pushdown"`) {
		t.Fatalf("optimize-sql failed (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+dbAssetOut.Asset.ID+"/convert-sql", devAuth.AccessToken, map[string]any{
		"sourceDriver": "oracle", "targetDriver": "postgresql", "sql": "SELECT id FROM orders WHERE ROWNUM <= 10;",
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"targetValidated":true`) || !strings.Contains(string(raw), "LIMIT 10") {
		t.Fatalf("convert-sql failed (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/workbench/"+dbAssetOut.Asset.ID+"/dependencies?database=app", devAuth.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("dependencies failed (%d): %s", resp.StatusCode, string(raw))
	}
	var depOut struct {
		Nodes []depGraphNode `json:"nodes"`
		Edges []depGraphEdge `json:"edges"`
	}
	_ = json.Unmarshal(raw, &depOut)
	if len(depOut.Nodes) < 3 || len(depOut.Edges) < 2 {
		t.Fatalf("expected >=3 nodes and >=2 edges, got nodes=%+v edges=%+v", depOut.Nodes, depOut.Edges)
	}

	// ---- Group 2: Async Masked Export (CSV download verifies PII mask) ----
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+dbAssetOut.Asset.ID+"/exports", devAuth.AccessToken, map[string]any{
		"database": "app", "format": "csv", "sql": "SELECT id, mobile_phone FROM orders;", "maxRows": 100,
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create export (%d): %s", resp.StatusCode, string(raw))
	}
	var expCreate struct {
		Job db.ExportJob `json:"job"`
	}
	_ = json.Unmarshal(raw, &expCreate)

	var completedJob db.ExportJob
	deadline := time.Now().Add(4 * time.Second)
	for time.Now().Before(deadline) {
		resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/workbench/exports", devAuth.AccessToken, nil)
		if resp.StatusCode == 200 {
			var listOut struct {
				Items []db.ExportJob `json:"items"`
			}
			_ = json.Unmarshal(raw, &listOut)
			for _, it := range listOut.Items {
				if it.ID == expCreate.Job.ID && it.Status == "completed" {
					completedJob = it
					break
				}
			}
			if completedJob.ID != "" {
				break
			}
		}
		time.Sleep(25 * time.Millisecond)
	}
	if completedJob.Status != "completed" || completedJob.RowCount != 2 || completedJob.MaskCount != 2 {
		t.Fatalf("expected completed masked export (rows=2, maskCount=2), got %+v", completedJob)
	}

	dlReq, _ := http.NewRequest(http.MethodGet, ts.URL+"/api/v1/workbench/exports/"+completedJob.ID+"/download", nil)
	dlReq.Header.Set("Authorization", "Bearer "+devAuth.AccessToken)
	dlResp, err := client.Do(dlReq)
	if err != nil {
		t.Fatalf("download export: %v", err)
	}
	dlBytes, _ := io.ReadAll(dlResp.Body)
	_ = dlResp.Body.Close()
	if dlResp.StatusCode != 200 || !strings.Contains(dlResp.Header.Get("Content-Disposition"), "attachment") {
		t.Fatalf("unexpected export download status=%d headers=%v", dlResp.StatusCode, dlResp.Header)
	}
	if strings.Contains(string(dlBytes), "13912345678") || !strings.Contains(string(dlBytes), "139****5678") {
		t.Fatalf("export file PII masking failed: %s", string(dlBytes))
	}

	// ---- Notification Channels + Scheduled SQL CRUD & Run ----
	var webhookHits atomic.Int32
	var lastWebhookBody string
	hookSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		b, _ := io.ReadAll(r.Body)
		lastWebhookBody = string(b)
		webhookHits.Add(1)
		w.WriteHeader(http.StatusOK)
	}))
	defer hookSrv.Close()

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/notifications/channels", adminAuth.AccessToken, map[string]any{
		"channelName": "Ops Feishu", "channelType": "feishu", "webhookUrl": hookSrv.URL, "secretToken": "sec-123", "enabled": true,
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create notification channel (%d): %s", resp.StatusCode, string(raw))
	}
	var chOut struct {
		Item db.NotificationChannel `json:"item"`
	}
	_ = json.Unmarshal(raw, &chOut)

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/notifications/channels", devAuth.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "Ops Feishu") {
		t.Fatalf("list notification channels (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/notifications/channels/"+chOut.Item.ID+"/test", adminAuth.AccessToken, nil)
	if resp.StatusCode != 200 || webhookHits.Load() != 1 || !strings.Contains(lastWebhookBody, `"msg_type":"text"`) {
		t.Fatalf("test notification channel failed (%d) hits=%d body=%s resp=%s", resp.StatusCode, webhookHits.Load(), lastWebhookBody, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/scheduled-sql", devAuth.AccessToken, map[string]any{
		"jobName": "Hourly Order Count", "assetId": dbAssetOut.Asset.ID, "database": "app",
		"cronExpr": "0 * * * *", "sql": "SELECT id, mobile_phone FROM orders;", "channelId": chOut.Item.ID, "enabled": true,
	})
	if resp.StatusCode != 201 {
		t.Fatalf("upsert scheduled sql (%d): %s", resp.StatusCode, string(raw))
	}
	var ssqlOut struct {
		Item db.ScheduledSQLJob `json:"item"`
	}
	_ = json.Unmarshal(raw, &ssqlOut)

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/workbench/scheduled-sql", devAuth.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "Hourly Order Count") {
		t.Fatalf("list scheduled sql (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/scheduled-sql/"+ssqlOut.Item.ID+"/run", devAuth.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"lastStatus":"succeeded"`) || webhookHits.Load() < 2 {
		t.Fatalf("run scheduled sql failed (%d) hits=%d: %s", resp.StatusCode, webhookHits.Load(), string(raw))
	}

	resp, _ = doJSON(t, client, http.MethodDelete, ts.URL+"/api/v1/workbench/scheduled-sql/"+ssqlOut.Item.ID, devAuth.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("delete scheduled sql failed: %d", resp.StatusCode)
	}

	// ---- Group 3: NoSQL / MQ Inspect (live ZK TCP probe + prod write guard) ----
	zkLn, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("listen zk mock: %v", err)
	}
	defer zkLn.Close()
	go func() {
		for {
			c, err := zkLn.Accept()
			if err != nil {
				return
			}
			buf := make([]byte, 32)
			_, _ = c.Read(buf)
			_, _ = c.Write([]byte("imok\n"))
			_ = c.Close()
		}
	}()
	zkAddr := zkLn.Addr().(*net.TCPAddr)
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", adminAuth.AccessToken, map[string]any{
		"projectId": projOut.Project.ID, "assetName": "zk-prod", "assetKind": "database",
		"driverKey": "zookeeper", "envTier": "prod", "host": "127.0.0.1", "port": zkAddr.Port,
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create zk asset (%d): %s", resp.StatusCode, string(raw))
	}
	var zkAssetOut struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &zkAssetOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/multimodal/"+zkAssetOut.Asset.ID+"/nosql/inspect", devAuth.AccessToken, map[string]any{
		"action": "overview",
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"reachable":true`) || !strings.Contains(string(raw), `"imok"`) {
		t.Fatalf("nosql inspect failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Non-read action on prod NoSQL asset must be blocked with 403.
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/multimodal/"+zkAssetOut.Asset.ID+"/nosql/inspect", devAuth.AccessToken, map[string]any{
		"action": "delete",
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 for prod nosql delete, got %d", resp.StatusCode)
	}

	// ---- Group 4: Batch SSH Exec blocking prod high-risk command + Active Sessions ----
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ssh/batch-exec", devAuth.AccessToken, map[string]any{
		"assetIds": []string{sshAssetOut.Asset.ID},
		"command":  "rm -rf /etc",
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"status":"blocked"`) {
		t.Fatalf("expected batch ssh exec blocked on prod high-risk command (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/ssh/sessions", devAuth.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"items":[]`) {
		t.Fatalf("list active ssh sessions failed (%d): %s", resp.StatusCode, string(raw))
	}

	// ---- Group 5: MFA TOTP setup + verify + status + disable ----
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/mfa/setup", devAuth.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("mfa setup (%d): %s", resp.StatusCode, string(raw))
	}
	var mfaSetup struct {
		Secret     string `json:"secret"`
		OtpauthURL string `json:"otpauthUrl"`
	}
	_ = json.Unmarshal(raw, &mfaSetup)
	if mfaSetup.Secret == "" || !strings.HasPrefix(mfaSetup.OtpauthURL, "otpauth://totp/") {
		t.Fatalf("unexpected mfa setup response: %s", string(raw))
	}

	// Invalid TOTP code rejected.
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/mfa/verify", devAuth.AccessToken, map[string]any{
		"code": "000000",
	})
	if resp.StatusCode != 400 {
		// Edge case: 1 in 1,000,000 chance 000000 happens to be current OTP; retry with 999999 if needed.
		resp2, _ := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/mfa/verify", devAuth.AccessToken, map[string]any{
			"code": "999999",
		})
		if resp2.StatusCode != 400 {
			t.Fatalf("expected 400 on invalid TOTP code, got %d / %d", resp.StatusCode, resp2.StatusCode)
		}
	}

	validCode, err := generateTOTPForStep(mfaSetup.Secret, time.Now().Unix()/30)
	if err != nil {
		t.Fatalf("generateTOTPForStep: %v", err)
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/mfa/verify", devAuth.AccessToken, map[string]any{
		"code": validCode,
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"enabled":true`) {
		t.Fatalf("mfa verify failed (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/auth/mfa/status", devAuth.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"enabled":true`) {
		t.Fatalf("mfa status failed (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/mfa/disable", devAuth.AccessToken, map[string]any{
		"code": validCode,
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"enabled":false`) {
		t.Fatalf("mfa disable failed (%d): %s", resp.StatusCode, string(raw))
	}

	// ---- Ticket Schedule + Due Execution ----
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workflows", adminAuth.AccessToken, map[string]any{
		"tplName": "Suite Flow", "isEnabled": true,
		"graph": workflow.Graph{
			Nodes: []workflow.Node{
				{ID: "s", Type: workflow.NodeStart},
				{ID: "a", Type: workflow.NodeApproval, Data: workflow.NodeData{Mode: workflow.ApprovalSingle, AssigneeRoles: []string{"dba"}}},
				{ID: "e", Type: workflow.NodeEnd},
			},
			Edges: []workflow.Edge{
				{ID: "e1", Source: "s", Target: "a"},
				{ID: "e2", Source: "a", Target: "e"},
			},
		},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create workflow (%d): %s", resp.StatusCode, string(raw))
	}
	var wfOut struct {
		Template db.WorkflowTemplate `json:"template"`
	}
	_ = json.Unmarshal(raw, &wfOut)
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workflows/"+wfOut.Template.ID+"/publish", adminAuth.AccessToken, map[string]any{})
	if resp.StatusCode != 200 {
		t.Fatalf("publish workflow: %d", resp.StatusCode)
	}

	// Saving a modified draft on an already-published template must keep verNum=0 draft visible on list.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workflows", adminAuth.AccessToken, map[string]any{
		"id": wfOut.Template.ID, "tplName": "Suite Flow", "isEnabled": true,
		"graph": workflow.Graph{
			Nodes: []workflow.Node{
				{ID: "s", Type: workflow.NodeStart},
				{ID: "p", Type: workflow.NodePolicyCheck},
				{ID: "a", Type: workflow.NodeApproval, Data: workflow.NodeData{Mode: workflow.ApprovalSingle, AssigneeRoles: []string{"dba"}}},
				{ID: "e", Type: workflow.NodeEnd},
			},
			Edges: []workflow.Edge{
				{ID: "e1", Source: "s", Target: "p"},
				{ID: "e2", Source: "p", Target: "a"},
				{ID: "e3", Source: "a", Target: "e"},
			},
		},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("save workflow draft after publish (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/workflows", adminAuth.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("list workflows (%d): %s", resp.StatusCode, string(raw))
	}
	var listWfOut struct {
		Items []struct {
			Template db.WorkflowTemplate  `json:"template"`
			Version  *db.WorkflowVersion  `json:"version"`
			HasDraft bool                 `json:"hasDraft"`
			Versions []db.WorkflowVersion `json:"versions"`
		} `json:"items"`
	}
	_ = json.Unmarshal(raw, &listWfOut)
	var matchedDraftCheck bool
	for _, it := range listWfOut.Items {
		if it.Template.ID == wfOut.Template.ID {
			matchedDraftCheck = true
			if !it.HasDraft || it.Version == nil || it.Version.VerNum != 0 {
				t.Fatalf("expected verNum=0 draft to take priority after save; got hasDraft=%v ver=%+v", it.HasDraft, it.Version)
			}
			var g workflow.Graph
			_ = json.Unmarshal(it.Version.GraphJSON, &g)
			if len(g.Nodes) != 4 {
				t.Fatalf("expected draft graph to have 4 nodes, got %d", len(g.Nodes))
			}
			if len(it.Versions) != 1 || it.Versions[0].VerNum != 1 {
				t.Fatalf("expected published versions=[v1] without v0, got %+v", it.Versions)
			}
		}
	}
	if !matchedDraftCheck {
		t.Fatalf("published+drafted workflow missing from GET /workflows")
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets", devAuth.AccessToken, map[string]any{
		"ticketKind": "sql_change", "projectId": projOut.Project.ID, "assetId": dbAssetOut.Asset.ID,
		"title": "Scheduled index add", "workflowTplId": wfOut.Template.ID,
		"payload": map[string]any{"database": "app", "sql": "CREATE INDEX idx_o ON orders(id);"},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create ticket (%d): %s", resp.StatusCode, string(raw))
	}
	var tktOut struct {
		Ticket db.Ticket `json:"ticket"`
	}
	_ = json.Unmarshal(raw, &tktOut)

	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+tktOut.Ticket.ID+"/approve", adminAuth.AccessToken, map[string]any{
		"decision": "approve", "remark": "LGTM",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("approve ticket: %d", resp.StatusCode)
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+tktOut.Ticket.ID+"/schedule", adminAuth.AccessToken, map[string]any{
		"scheduledMs": time.Now().Add(-1 * time.Second).UnixMilli(),
		"windowLabel": "Maintenance Window 02:00",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("schedule ticket (%d): %s", resp.StatusCode, string(raw))
	}

	srv.processDueTicketSchedules(context.Background())

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/tickets/"+tktOut.Ticket.ID+"/schedule", devAuth.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"status":"succeeded"`) {
		t.Fatalf("expected ticket schedule succeeded (%d): %s", resp.StatusCode, string(raw))
	}

	// ---- Desktop Sync Bundle (zero passwords) ----
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/saved-queries", devAuth.AccessToken, map[string]any{
		"title": "Orders Check", "sql": "SELECT count(*) FROM orders;", "visibility": "team",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("save query (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/sync/desktop-bundle", devAuth.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("desktop bundle (%d): %s", resp.StatusCode, string(raw))
	}
	bundleStr := string(raw)
	if strings.Contains(bundleStr, "SuperSecret") || strings.Contains(bundleStr, "secretBlob") || strings.Contains(bundleStr, "v1:") {
		t.Fatalf("desktop sync bundle leaked credentials: %s", bundleStr)
	}
	if !strings.Contains(bundleStr, "pg-dev") || !strings.Contains(bundleStr, "envPolicies") || !strings.Contains(bundleStr, "Orders Check") {
		t.Fatalf("desktop sync bundle missing expected sections: %s", bundleStr)
	}

	// ---- Delete Notification Channel ----
	resp, _ = doJSON(t, client, http.MethodDelete, ts.URL+"/api/v1/notifications/channels/"+chOut.Item.ID, adminAuth.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("delete notification channel: %d", resp.StatusCode)
	}

	// ---- Prometheus /metrics ----
	mResp, err := client.Get(ts.URL + "/metrics")
	if err != nil {
		t.Fatalf("GET /metrics: %v", err)
	}
	mBody, _ := io.ReadAll(mResp.Body)
	_ = mResp.Body.Close()
	if mResp.StatusCode != 200 || !strings.Contains(mResp.Header.Get("Content-Type"), "text/plain; version=0.0.4") {
		t.Fatalf("unexpected /metrics status=%d ctype=%s", mResp.StatusCode, mResp.Header.Get("Content-Type"))
	}
	mStr := string(mBody)
	for _, metricName := range []string{
		"quesail_http_requests_total",
		"quesail_active_ssh_sessions",
		"quesail_go_goroutines",
		"quesail_process_uptime_seconds",
		"quesail_export_jobs_total",
		"quesail_migration_jobs_total",
	} {
		if !strings.Contains(mStr, metricName) {
			t.Fatalf("/metrics missing %s:\n%s", metricName, mStr)
		}
	}
}

func TestAssetPrivacyRBACAndAIConfigRBAC(t *testing.T) {
	mockW := &worker.MockClient{}
	ts, _, st := setupSuiteServer(t, mockW)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Super Admin", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap (%d): %s", resp.StatusCode, string(raw))
	}
	var adminAuth struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &adminAuth)

	roles, _ := st.ListRoles(context.Background())
	var devRoleID string
	for _, r := range roles {
		if r.RoleCode == "developer" {
			devRoleID = r.ID
		}
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", adminAuth.AccessToken, map[string]any{
		"username": "dev1", "displayName": "Dev 1", "email": "dev1@priv.test", "password": "DevPass123!", "mustResetPw": false, "roleIds": []string{devRoleID},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create dev1 (%d): %s", resp.StatusCode, string(raw))
	}
	var devUser struct {
		User db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &devUser)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/projects", adminAuth.AccessToken, map[string]any{
		"projCode": "priv-proj", "projName": "Privacy Project",
		"members": []map[string]any{{"userId": devUser.User.ID, "isOwner": false}},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create project (%d): %s", resp.StatusCode, string(raw))
	}
	var projOut struct {
		Project db.Project `json:"project"`
	}
	_ = json.Unmarshal(raw, &projOut)

	// Prod asset without explicit hideEndpoint defaults to hideEndpoint=true; dev asset defaults to false.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", adminAuth.AccessToken, map[string]any{
		"projectId": projOut.Project.ID, "assetName": "prod-pg", "assetKind": "database",
		"driverKey": "postgresql", "envTier": "prod", "host": "10.88.1.99", "port": 5432,
		"dbName": "prod_app", "username": "prod_ro", "jumpProfileId": "jump-1",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create prod asset (%d): %s", resp.StatusCode, string(raw))
	}
	var prodAsset struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &prodAsset)
	if !prodAsset.Asset.HideEndpoint {
		t.Fatalf("expected prod asset to default hideEndpoint=true, got %+v", prodAsset.Asset)
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", adminAuth.AccessToken, map[string]any{
		"projectId": projOut.Project.ID, "assetName": "dev-pg", "assetKind": "database",
		"driverKey": "postgresql", "envTier": "dev", "host": "10.88.2.10", "port": 5432,
		"dbName": "dev_app", "username": "dev_user",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create dev asset (%d): %s", resp.StatusCode, string(raw))
	}
	var devAsset struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &devAsset)
	if devAsset.Asset.HideEndpoint {
		t.Fatalf("expected dev asset to default hideEndpoint=false, got %+v", devAsset.Asset)
	}

	// Login as dev1.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
		"mode": "local", "username": "dev1", "password": "DevPass123!",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("dev1 login (%d): %s", resp.StatusCode, string(raw))
	}
	var devAuth struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &devAuth)

	// Developer must receive 403 on asset create/update/delete/import and AI config PUT.
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", devAuth.AccessToken, map[string]any{
		"projectId": projOut.Project.ID, "assetName": "x", "assetKind": "database",
		"driverKey": "mysql", "envTier": "dev", "host": "127.0.0.1", "port": 3306,
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 for developer POST /assets, got %d", resp.StatusCode)
	}
	resp, _ = doJSON(t, client, http.MethodPatch, ts.URL+"/api/v1/assets/"+devAsset.Asset.ID, devAuth.AccessToken, map[string]any{
		"assetName": "renamed",
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 for developer PATCH /assets, got %d", resp.StatusCode)
	}
	resp, _ = doJSON(t, client, http.MethodDelete, ts.URL+"/api/v1/assets/"+devAsset.Asset.ID, devAuth.AccessToken, nil)
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 for developer DELETE /assets, got %d", resp.StatusCode)
	}
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets/import-quesail", devAuth.AccessToken, map[string]any{
		"groups": []any{}, "connections": []any{},
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 for developer POST /assets/import-quesail, got %d", resp.StatusCode)
	}
	resp, _ = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/ai/config", devAuth.AccessToken, map[string]any{
		"provider": "openai-compatible", "baseUrl": "https://evil.example.com/v1", "model": "gpt-4o",
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 for developer PUT /ai/config, got %d", resp.StatusCode)
	}

	// Developer GET /assets strips host/port/username/jumpProfileId for hideEndpoint=true.
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/assets", devAuth.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("dev GET /assets (%d): %s", resp.StatusCode, string(raw))
	}
	var devAssets struct {
		Items []db.Asset `json:"items"`
	}
	_ = json.Unmarshal(raw, &devAssets)
	var seenProd, seenDev bool
	for _, a := range devAssets.Items {
		if a.ID == prodAsset.Asset.ID {
			seenProd = true
			if a.Host != "" || a.Port != 0 || a.Username != "" || a.JumpProfileID != "" || !a.EndpointHidden {
				t.Fatalf("expected prod endpoint stripped for developer, got %+v", a)
			}
		}
		if a.ID == devAsset.Asset.ID {
			seenDev = true
			if a.Host != "10.88.2.10" || a.Port != 5432 || a.EndpointHidden {
				t.Fatalf("expected dev endpoint visible for developer, got %+v", a)
			}
		}
	}
	if !seenProd || !seenDev {
		t.Fatalf("expected both assets in dev GET /assets")
	}

	// Desktop sync bundle also strips hidden endpoint for developer.
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/sync/desktop-bundle", devAuth.AccessToken, nil)
	if resp.StatusCode != 200 || strings.Contains(string(raw), "10.88.1.99") {
		t.Fatalf("desktop-bundle leaked hidden endpoint (%d): %s", resp.StatusCode, string(raw))
	}

	// Super admin sees full host/port for hideEndpoint=true asset.
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/assets", adminAuth.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("admin GET /assets (%d): %s", resp.StatusCode, string(raw))
	}
	var adminAssets struct {
		Items []db.Asset `json:"items"`
	}
	_ = json.Unmarshal(raw, &adminAssets)
	for _, a := range adminAssets.Items {
		if a.ID == prodAsset.Asset.ID {
			if a.Host != "10.88.1.99" || a.Port != 5432 || a.Username != "prod_ro" || a.EndpointHidden {
				t.Fatalf("expected super_admin to see full prod endpoint, got %+v", a)
			}
		}
	}

	// Super admin configures AI config; developer gets canConfigure=false & empty baseUrl.
	resp, raw = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/ai/config", adminAuth.AccessToken, map[string]any{
		"provider": "openai-compatible", "baseUrl": "https://api.openai.com/v1", "model": "gpt-4o-mini", "apiKey": "sk-test-123",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("admin PUT /ai/config (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/ai/config", devAuth.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("dev GET /ai/config (%d): %s", resp.StatusCode, string(raw))
	}
	var devAI map[string]any
	_ = json.Unmarshal(raw, &devAI)
	if devAI["canConfigure"] != false || devAI["baseUrl"] != "" {
		t.Fatalf("expected canConfigure=false and redacted baseUrl for dev, got %+v", devAI)
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/ai/config", adminAuth.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("admin GET /ai/config (%d): %s", resp.StatusCode, string(raw))
	}
	var adminAI map[string]any
	_ = json.Unmarshal(raw, &adminAI)
	if adminAI["canConfigure"] != true || adminAI["baseUrl"] != "https://api.openai.com/v1" {
		t.Fatalf("expected canConfigure=true and full baseUrl for super_admin, got %+v", adminAI)
	}
}

func TestTicketImpactPreviewSubmitAndRefreshWithSQLite(t *testing.T) {
	ctx := context.Background()
	targetDB, err := sql.Open("sqlite", filepath.Join(t.TempDir(), "target.db"))
	if err != nil {
		t.Fatalf("open sqlite target: %v", err)
	}
	defer targetDB.Close()

	for _, ddl := range []string{
		`PRAGMA foreign_keys = ON;`,
		`CREATE TABLE orders (id INTEGER PRIMARY KEY, status TEXT NOT NULL, amount INTEGER NOT NULL);`,
		`CREATE TABLE order_items (id INTEGER PRIMARY KEY, order_id INTEGER NOT NULL REFERENCES orders(id) ON DELETE CASCADE, sku TEXT NOT NULL);`,
		`CREATE VIEW v_active_orders AS SELECT id, amount FROM orders WHERE status = 'open';`,
		`INSERT INTO orders (id, status, amount) VALUES (1, 'old', 100), (2, 'old', 200), (3, 'open', 300);`,
		`INSERT INTO order_items (id, order_id, sku) VALUES (10, 1, 'A'), (11, 1, 'B'), (12, 2, 'C'), (13, 3, 'D');`,
	} {
		if _, err := targetDB.Exec(ddl); err != nil {
			t.Fatalf("seed target sqlite %q: %v", ddl, err)
		}
	}

	var pgExecutedSQL []string
	mockW := &worker.MockClient{
		QueryFn: func(qCtx context.Context, p worker.QueryParams) (worker.QueryResult, error) {
			if p.TicketExec {
				pgExecutedSQL = append(pgExecutedSQL, p.SQL)
				return worker.QueryResult{AffectedRows: 1, ElapsedMs: 4}, nil
			}
			if !p.Profile.ReadOnly {
				t.Fatalf("impact analysis query MUST run with ReadOnly=true")
			}
			rows, err := targetDB.QueryContext(qCtx, p.SQL)
			if err != nil {
				return worker.QueryResult{Error: err.Error()}, nil
			}
			defer rows.Close()
			cols, _ := rows.Columns()
			var outRows [][]any
			for rows.Next() {
				vals := make([]any, len(cols))
				ptrs := make([]any, len(cols))
				for i := range vals {
					ptrs[i] = &vals[i]
				}
				if err := rows.Scan(ptrs...); err != nil {
					return worker.QueryResult{Error: err.Error()}, nil
				}
				for i, v := range vals {
					if b, ok := v.([]byte); ok {
						vals[i] = string(b)
					}
				}
				outRows = append(outRows, vals)
			}
			return worker.QueryResult{Columns: cols, Rows: outRows}, nil
		},
		TableDetailFn: func(_ context.Context, p worker.TableDetailParams) (worker.TableDetailResult, error) {
			if strings.EqualFold(p.Table, "orders") {
				return worker.TableDetailResult{
					Exists:  true,
					Objects: json.RawMessage(`[{"kind":3,"name":"trg_orders_audit","enabled":true}]`),
				}, nil
			}
			return worker.TableDetailResult{Exists: true, Objects: json.RawMessage(`[]`)}, nil
		},
		SchemaFn: func(_ context.Context, p worker.SchemaParams) (worker.SchemaResult, error) {
			return worker.SchemaResult{
				Databases: []string{"main"},
				Tables: []worker.SchemaTable{
					{Schema: "main", Name: "orders", Kind: "table"},
					{Schema: "main", Name: "order_items", Kind: "table"},
					{Schema: "main", Name: "v_active_orders", Kind: "view"},
				},
			}, nil
		},
		ObjectSourceFn: func(_ context.Context, p worker.ObjectSourceParams) (worker.ObjectSourceResult, error) {
			if p.Node.Name == "v_active_orders" {
				return worker.ObjectSourceResult{
					Exists: true, Kind: "view", Name: "v_active_orders",
					SQL: "CREATE VIEW v_active_orders AS SELECT id, amount FROM orders WHERE status = 'open';",
				}, nil
			}
			return worker.ObjectSourceResult{Exists: false}, nil
		},
	}

	ts, _, st := setupSuiteServer(t, mockW)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Admin", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap (%d): %s", resp.StatusCode, string(raw))
	}
	var adminAuth struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &adminAuth)

	proj, _ := st.CreateProject(ctx, db.Project{ProjCode: "imp", ProjName: "Impact Project"}, nil)
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", adminAuth.AccessToken, map[string]any{
		"projectId": proj.ID, "assetName": "sqlite-orders", "assetKind": "database",
		"driverKey": "sqlite", "envTier": "prod", "host": "local", "port": 0, "dbName": "main",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create sqlite asset (%d): %s", resp.StatusCode, string(raw))
	}
	var sqliteAsset struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &sqliteAsset)

	// 1. Impact Preview for DELETE + UPDATE + INSERT VALUES.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/impact-preview", adminAuth.AccessToken, map[string]any{
		"assetId":  sqliteAsset.Asset.ID,
		"database": "main",
		"schema":   "main",
		"sql":      "DELETE FROM orders WHERE status = 'old';\nUPDATE orders SET amount = amount + 10 WHERE status = 'open';\nINSERT INTO orders (id, status, amount) VALUES (4, 'new', 50), (5, 'new', 60);",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("impact-preview (%d): %s", resp.StatusCode, string(raw))
	}
	var prevOut struct {
		Impact ticket.ImpactReport `json:"impact"`
	}
	_ = json.Unmarshal(raw, &prevOut)
	if prevOut.Impact.TotalAffectedRows != 5 || len(prevOut.Impact.Statements) != 3 || !prevOut.Impact.HasRelatedImpact {
		t.Fatalf("unexpected impact preview: %+v", prevOut.Impact)
	}
	delStmt := prevOut.Impact.Statements[0]
	if delStmt.AffectedRows != 2 || delStmt.EstimationMode != "exact_count" || !delStmt.HasWhereClause {
		t.Fatalf("unexpected DELETE impact: %+v", delStmt)
	}
	if prevOut.Impact.Statements[1].AffectedRows != 1 || prevOut.Impact.Statements[2].AffectedRows != 2 || prevOut.Impact.Statements[2].EstimationMode != "values_count" {
		t.Fatalf("unexpected UPDATE/INSERT impacts: %+v", prevOut.Impact.Statements)
	}
	var sawFKCascade, sawTrigger, sawView bool
	for _, rel := range delStmt.RelatedImpacts {
		switch rel.RelationKind {
		case "fk_child_cascade":
			sawFKCascade = true
			if rel.TableName != "order_items" || rel.EstimatedRows != 3 {
				t.Fatalf("expected order_items cascade estimatedRows=3, got %+v", rel)
			}
		case "trigger":
			sawTrigger = true
		case "view":
			sawView = true
		}
	}
	if !sawFKCascade || !sawTrigger || !sawView {
		t.Fatalf("expected fk_child_cascade + trigger + view in relatedImpacts, got %+v", delStmt.RelatedImpacts)
	}

	// 2. Submit ticket with database, schema, and automatic impact + prod cascade high risk escalation.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets", adminAuth.AccessToken, map[string]any{
		"ticketKind": "sql_change",
		"projectId":  proj.ID,
		"assetId":    sqliteAsset.Asset.ID,
		"title":      "Clean old orders",
		"payload": map[string]any{
			"database": "main",
			"schema":   "main",
			"sql":      "DELETE FROM orders WHERE status = 'old';",
		},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("submit ticket (%d): %s", resp.StatusCode, string(raw))
	}
	var tktOut struct {
		Ticket db.Ticket `json:"ticket"`
	}
	_ = json.Unmarshal(raw, &tktOut)
	if tktOut.Ticket.RiskLevel != "high" {
		t.Fatalf("expected prod cascade impact to escalate riskLevel=high, got %s", tktOut.Ticket.RiskLevel)
	}
	var tktPayload ticket.Payload
	_ = json.Unmarshal(tktOut.Ticket.PayloadJSON, &tktPayload)
	if tktPayload.Impact == nil || tktPayload.Impact.TotalAffectedRows != 2 || tktPayload.Schema != "main" {
		t.Fatalf("expected persisted ticket payload impact=2 and schema=main, got %+v", tktPayload)
	}

	// 3. Mutate underlying target SQLite data and call POST /tickets/{id}/impact-refresh.
	if _, err := targetDB.Exec(`INSERT INTO orders (id, status, amount) VALUES (99, 'old', 999);`); err != nil {
		t.Fatalf("insert extra old order: %v", err)
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+tktOut.Ticket.ID+"/impact-refresh", adminAuth.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("impact-refresh (%d): %s", resp.StatusCode, string(raw))
	}
	var refOut struct {
		Ticket db.Ticket           `json:"ticket"`
		Impact ticket.ImpactReport `json:"impact"`
	}
	_ = json.Unmarshal(raw, &refOut)
	if refOut.Impact.TotalAffectedRows != 3 {
		t.Fatalf("expected refreshed totalAffectedRows=3, got %+v", refOut.Impact)
	}
	var refPayload ticket.Payload
	_ = json.Unmarshal(refOut.Ticket.PayloadJSON, &refPayload)
	if refPayload.Impact == nil || refPayload.Impact.TotalAffectedRows != 3 {
		t.Fatalf("expected persisted refreshed impact=3 on ticket, got %+v", refPayload.Impact)
	}

	// 4. Verify PostgreSQL ticket execution prepends SET search_path TO "<schema>", public;.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", adminAuth.AccessToken, map[string]any{
		"projectId": proj.ID, "assetName": "pg-analytics", "assetKind": "database",
		"driverKey": "postgresql", "envTier": "dev", "host": "127.0.0.1", "port": 5432, "dbName": "warehouse",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create pg asset (%d): %s", resp.StatusCode, string(raw))
	}
	var pgAsset struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &pgAsset)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets", adminAuth.AccessToken, map[string]any{
		"ticketKind": "sql_change",
		"projectId":  proj.ID,
		"assetId":    pgAsset.Asset.ID,
		"title":      "Update analytics schema",
		"payload": map[string]any{
			"database": "warehouse",
			"schema":   "analytics",
			"sql":      "UPDATE events SET processed = true WHERE id = 1;",
		},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("submit pg ticket (%d): %s", resp.StatusCode, string(raw))
	}
	var pgTkt struct {
		Ticket db.Ticket `json:"ticket"`
	}
	_ = json.Unmarshal(raw, &pgTkt)
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+pgTkt.Ticket.ID+"/approve", adminAuth.AccessToken, map[string]any{
		"decision": "approve", "remark": "ok",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("approve pg ticket: %d", resp.StatusCode)
	}
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+pgTkt.Ticket.ID+"/execute", adminAuth.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("execute pg ticket: %d", resp.StatusCode)
	}
	if len(pgExecutedSQL) == 0 || !strings.Contains(pgExecutedSQL[0], fmt.Sprintf(`SET search_path TO "analytics", public;`)) {
		t.Fatalf("expected PostgreSQL execution to honor schema via SET search_path, got %+v", pgExecutedSQL)
	}
}
