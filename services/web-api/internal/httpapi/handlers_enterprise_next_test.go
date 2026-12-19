package httpapi

import (
	"context"
	"encoding/base64"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"sync"
	"testing"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestEnterpriseNextERModelLOBEdgeAndAIOps(t *testing.T) {
	killedPID := ""
	mockW := &worker.MockClient{
		SchemaFn: func(_ context.Context, _ worker.SchemaParams) (worker.SchemaResult, error) {
			return worker.SchemaResult{
				Tables: []worker.SchemaTable{
					{
						Schema: "public", Name: "users",
						Columns: []worker.SchemaColumn{
							{Name: "id", Type: "bigint", PrimaryKey: true},
						},
					},
				},
			}, nil
		},
		ConvertSQLFn: func(_ context.Context, p worker.ConvertSQLParams) (worker.ConvertSQLResult, error) {
			return worker.ConvertSQLResult{ConvertedSQL: "/* converted */ " + p.SQL}, nil
		},
		QueryFn: func(_ context.Context, p worker.QueryParams) (worker.QueryResult, error) {
			if p.SQL != "" && (len(p.SQL) > 6) {
				return worker.QueryResult{
					Columns: []string{"total_len", "chunk_val"},
					Rows:    [][]any{{int64(120), "chunk_payload_data"}},
				}, nil
			}
			return worker.QueryResult{}, nil
		},
		DBMonitorFn: func(_ context.Context, _ worker.DBMonitorParams) (worker.DBMonitorResult, error) {
			sessRaw, _ := json.Marshal([]map[string]any{
				{"sessionId": "pid-999", "user": "dba_tmp", "state": "active", "durationMs": 4200, "sqlText": "UPDATE orders SET status='X'"},
			})
			edgeRaw, _ := json.Marshal([]map[string]any{
				{"waiterPid": "pid-1001", "blockerPid": "pid-999", "lockMode": "ExclusiveLock", "object": "orders"},
			})
			return worker.DBMonitorResult{Sessions: sessRaw, LockEdges: edgeRaw}, nil
		},
		SlowSQLFn: func(_ context.Context, _ worker.SlowSQLParams) (worker.SlowSQLResult, error) {
			return worker.SlowSQLResult{
				Entries: []worker.SlowSQLEntry{
					{SQLDigest: "SELECT * FROM orders WHERE note = 'x'", ExecCount: 42, MaxTimeMs: 3200, TotalTimeMs: 50000, RowsExamined: 120000},
				},
			}, nil
		},
		ExplainFn: func(_ context.Context, _ worker.ExplainParams) (worker.ExplainResult, error) {
			return worker.ExplainResult{PlanText: "Seq Scan on orders"}, nil
		},
		KillSessionFn: func(_ context.Context, p worker.KillSessionParams) (worker.KillSessionResult, error) {
			killedPID = p.SessionID
			return worker.KillSessionResult{Killed: true, Message: "terminated"}, nil
		},
	}

	ts, st, srv := setupTestServerWithMock(t, mockW)
	token, srcID, _ := bootstrapAndCreateTwoAssets(t, ts, false, "dev")
	client := ts.Client()

	// 1. Telemetry traceparent header & /api/v1/telemetry/traces
	resp, raw := doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/health", "", nil)
	if resp.Header.Get("traceparent") == "" {
		t.Fatalf("expected W3C traceparent response header")
	}
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/telemetry/traces", token, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("telemetry traces failed: %d %s", resp.StatusCode, string(raw))
	}

	// 2. Offline ER .qmodel engineering + diff against live DB
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/er-models", token, map[string]any{
		"modelName": "core_er", "driverKey": "oracle",
		"modelJson": map[string]any{
			"tables": []map[string]any{
				{
					"name": "users",
					"columns": []map[string]any{
						{"name": "id", "type": "bigint", "primaryKey": true},
						{"name": "dept", "type": "varchar(64)", "nullable": true},
					},
				},
			},
		},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("save ER model failed (%d): %s", resp.StatusCode, string(raw))
	}
	var mOut struct{ Model db.ERModelProject `json:"model"` }
	_ = json.Unmarshal(raw, &mOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/er-models/diff", token, map[string]any{
		"mode": "model_vs_live", "modelId": mOut.Model.ID, "targetAssetId": srcID,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("er diff failed (%d): %s", resp.StatusCode, string(raw))
	}
	var diffOut struct {
		DiffCount    int    `json:"diffCount"`
		MigrationSQL string `json:"migrationSql"`
	}
	_ = json.Unmarshal(raw, &diffOut)
	if diffOut.DiffCount == 0 || diffOut.MigrationSQL == "" {
		t.Fatalf("expected non-empty ER diff and migration SQL, got %+v", diffOut)
	}

	// 3. Large LOB chunk streaming
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+srcID+"/lob-chunk", token, map[string]any{
		"table": "orders", "column": "payload", "pkValues": map[string]any{"id": 1}, "offset": 0, "chunkBytes": 64,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("lob-chunk failed (%d): %s", resp.StatusCode, string(raw))
	}
	var lobOut struct {
		TotalBytes int64  `json:"totalBytes"`
		Data       string `json:"data"`
	}
	_ = json.Unmarshal(raw, &lobOut)
	if lobOut.TotalBytes != 120 || lobOut.Data != "chunk_payload_data" {
		t.Fatalf("unexpected lob chunk payload: %+v", lobOut)
	}

	// 4. AIOps fault attribution
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/aiops/"+srcID+"/attribute", token, map[string]any{
		"triggerKind": "lock_block", "lookbackHours": 24,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("aiops attribute failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 5. Edge topology & failover probe
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/edge/topology", token, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("edge topology failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 6. JIT Auto-Revoke Reaper (expired break-glass session -> kills matching active DB session + logs revocation)
	adminU, _ := st.GetUserByUsername(context.Background(), "admin")
	_, _ = st.CreateBreakGlassSession(context.Background(), db.BreakGlassSession{
		ID: db.NewUUIDv7(), SessionNo: "BG-EXP-1", UserID: adminU.ID, Username: "dba_tmp",
		AssetID: srcID, AssetName: "src-ora", Reason: "urgent fix", AccessScope: "write",
		SessionState: "active", ExpireMs: time.Now().Add(-5 * time.Minute).UnixMilli(),
	})
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/break-glass/reap-expired", token, map[string]any{})
	if resp.StatusCode != 200 {
		t.Fatalf("jit reap failed (%d): %s", resp.StatusCode, string(raw))
	}
	if killedPID != "pid-999" {
		t.Fatalf("expected reaper to terminate pid-999, got %q", killedPID)
	}

	// 7. SAML 2.0 + IM SSO + OrgSync Offboarding Revocation
	resp, raw = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/admin/sso/enterprise", token, map[string]any{
		"feishu":  map[string]any{"enabled": true, "appId": "cli_test", "defaultRole": "developer"},
		"saml":    map[string]any{"enabled": true, "spEntityId": "urn:quesail:sp", "groupAttribute": "groups", "defaultRole": "developer"},
		"orgSync": map[string]any{"autoCreateUsers": true, "autoRevokeGrantsOnOffboard": true, "syncIntervalMinutes": 60},
	})
	if resp.StatusCode != 200 {
		t.Fatalf("save enterprise sso failed (%d): %s", resp.StatusCode, string(raw))
	}
	samlXML := `<samlp:Response xmlns:samlp="urn:oasis:names:tc:SAML:2.0:protocol"><saml:Assertion xmlns:saml="urn:oasis:names:tc:SAML:2.0:assertion"><saml:Subject><saml:NameID>saml_alice</saml:NameID></saml:Subject></saml:Assertion></samlp:Response>`
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/saml/acs", "", map[string]any{
		"samlResponse": base64.StdEncoding.EncodeToString([]byte(samlXML)),
	})
	if resp.StatusCode != 200 {
		t.Fatalf("saml acs login failed (%d): %s", resp.StatusCode, string(raw))
	}
	aliceU, err := st.GetUserByUsername(context.Background(), "saml_alice")
	if err != nil {
		t.Fatalf("expected saml_alice to be provisioned: %v", err)
	}
	_, _ = st.CreateUserAssetGrant(context.Background(), db.UserAssetGrant{
		UserID: aliceU.ID, AssetID: srcID, DatabaseName: "*", SchemaName: "*", AccessMode: "read", GrantedBy: "admin",
	})
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/admin/org-sync/run", token, map[string]any{
		"provider": "feishu",
		"members":  []map[string]any{{"username": "saml_alice", "status": "offboarded"}},
	})
	if resp.StatusCode != 200 {
		t.Fatalf("org-sync offboard failed (%d): %s", resp.StatusCode, string(raw))
	}
	aliceAfter, _ := st.GetUserByUsername(context.Background(), "saml_alice")
	if aliceAfter.IsActive {
		t.Fatalf("expected offboarded user saml_alice to be disabled")
	}

	// 8. Query Concurrency Quota (429) & Slow-Query Circuit Breaker (503 + Reset)
	_ = srv
	resp, raw = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/stability/guard/config", token, map[string]any{
		"enabled": true, "maxConcurrentPerTenant": 1, "maxConcurrentPerAsset": 2,
		"slowThresholdMs": 1, "breakerTripCount": 1, "breakerWindowSec": 60, "breakerCooldownSec": 30,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("update guard config failed: %d", resp.StatusCode)
	}
	gate := make(chan struct{})
	var releaseOnce sync.Once
	mockW.QueryFn = func(_ context.Context, _ worker.QueryParams) (worker.QueryResult, error) {
		<-gate
		return worker.QueryResult{Columns: []string{"ok"}, Rows: [][]any{{1}}}, nil
	}
	doneFirst := make(chan int, 1)
	go func() {
		r1, _ := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+srcID+"/query", token, map[string]any{"sql": "SELECT 1"})
		doneFirst <- r1.StatusCode
	}()
	time.Sleep(40 * time.Millisecond)
	r2, _ := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+srcID+"/query", token, map[string]any{"sql": "SELECT 1"})
	releaseOnce.Do(func() { close(gate) })
	<-doneFirst
	if r2.StatusCode != http.StatusTooManyRequests {
		t.Fatalf("expected second concurrent query to receive 429, got %d", r2.StatusCode)
	}
	time.Sleep(5 * time.Millisecond)
	r3, _ := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+srcID+"/query", token, map[string]any{"sql": "SELECT 1"})
	if r3.StatusCode != http.StatusServiceUnavailable {
		t.Fatalf("expected tripped circuit breaker to return 503, got %d", r3.StatusCode)
	}
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/stability/guard/reset/"+srcID, token, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("expected guard reset 200, got %d", resp.StatusCode)
	}
	_ = httptest.NewRequest // keep import clean if needed
}

func TestDataTasksExportsAndScheduledSQLRoutes(t *testing.T) {
	mockW := &worker.MockClient{}
	ts, _, _ := setupTestServerWithMock(t, mockW)
	token, srcID, _ := bootstrapAndCreateTwoAssets(t, ts, false, "dev")
	client := ts.Client()

	for _, p := range []string{"/api/v1/workbench/exports", "/api/v1/exports"} {
		resp, raw := doJSON(t, client, http.MethodGet, ts.URL+p, token, nil)
		if resp.StatusCode != http.StatusOK {
			t.Fatalf("GET %s failed (%d): %s", p, resp.StatusCode, string(raw))
		}
	}

	for _, p := range []string{"/api/v1/workbench/scheduled-sql", "/api/v1/scheduled-sql"} {
		resp, raw := doJSON(t, client, http.MethodGet, ts.URL+p, token, nil)
		if resp.StatusCode != http.StatusOK {
			t.Fatalf("GET %s failed (%d): %s", p, resp.StatusCode, string(raw))
		}
	}

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/scheduled-sql", token, map[string]any{
		"name":      "daily_check",
		"isEnabled": true,
		"assetId":   srcID,
		"sql":       "SELECT 1",
		"cronExpr":  "0 8 * * *",
	})
	if resp.StatusCode != http.StatusCreated {
		t.Fatalf("POST /api/v1/scheduled-sql failed (%d): %s", resp.StatusCode, string(raw))
	}
	var out struct {
		Item struct {
			Name      string `json:"name"`
			JobName   string `json:"jobName"`
			IsEnabled bool   `json:"isEnabled"`
			Enabled   bool   `json:"enabled"`
		} `json:"item"`
	}
	if err := json.Unmarshal(raw, &out); err != nil {
		t.Fatalf("unmarshal scheduled sql item: %v", err)
	}
	if out.Item.Name != "daily_check" || out.Item.JobName != "daily_check" || !out.Item.IsEnabled || !out.Item.Enabled {
		t.Fatalf("unexpected scheduled sql response: %+v", out.Item)
	}
}
