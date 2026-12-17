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

func TestPhase3NormalizeAndAggregateSlowFingerprints(t *testing.T) {
	entries := []worker.SlowSQLEntry{
		{
			SQLDigest:    "SELECT * FROM orders WHERE user_id = 1001 AND status IN ('PAID', 'SHIPPED')",
			ExecCount:    5,
			TotalTimeMs:  600,
			MaxTimeMs:    240,
			RowsExamined: 60000,
		},
		{
			SQLDigest:    "/* trace */ SELECT * FROM orders WHERE user_id = 2002 AND status IN ('NEW')",
			ExecCount:    3,
			TotalTimeMs:  600,
			MaxTimeMs:    310,
			RowsExamined: 80000,
		},
		{
			SQLDigest:    "SELECT id FROM products WHERE name LIKE '%shoe%'",
			ExecCount:    2,
			TotalTimeMs:  100,
			MaxTimeMs:    80,
			RowsExamined: 500,
		},
	}

	fps := aggregateSlowSQLFingerprints(entries)
	if len(fps) != 2 {
		t.Fatalf("expected 2 grouped fingerprints, got %d (%+v)", len(fps), fps)
	}
	top := fps[0]
	if top.ExecCount != 8 {
		t.Fatalf("expected top ExecCount=8, got %d", top.ExecCount)
	}
	// Total time: 5*120 + 3*200 = 1200, second = 100 -> top pct should be > 90%
	if top.TotalTimePct <= 90 {
		t.Fatalf("expected top TotalTimePct > 90, got %.2f", top.TotalTimePct)
	}
	if !strings.Contains(top.OptimizationHint, "SELECT *") {
		t.Fatalf("expected SELECT * hint on top fingerprint, got %q", top.OptimizationHint)
	}
	if !strings.Contains(fps[1].OptimizationHint, "LIKE") {
		t.Fatalf("expected LIKE hint on second fingerprint, got %q", fps[1].OptimizationHint)
	}
}

func TestPhase3BuildStorageStatsSQLDialects(t *testing.T) {
	cases := []struct {
		driver string
		schema string
		wantOK bool
		needle string
	}{
		{"postgresql", "public", true, "pg_stat_user_tables"},
		{"mysql", "appdb", true, "information_schema.tables"},
		{"dameng", "TEST", true, "ALL_TABLES"},
		{"sqlserver", "dbo", true, "sys.allocation_units"},
		{"clickhouse", "", true, "system.parts"},
		{"redis", "", false, ""},
	}
	for _, tc := range cases {
		sql, ok := buildStorageStatsSQL(tc.driver, tc.schema, 25)
		if ok != tc.wantOK {
			t.Fatalf("driver=%s expected ok=%v got %v", tc.driver, tc.wantOK, ok)
		}
		if tc.needle != "" && !strings.Contains(sql, tc.needle) {
			t.Fatalf("driver=%s expected SQL to contain %q, got %s", tc.driver, tc.needle, sql)
		}
	}
}

func TestPhase3AIChatAndDiagnosticsEndpoints(t *testing.T) {
	mock := &worker.MockClient{
		SchemaFn: func(_ context.Context, _ worker.SchemaParams) (worker.SchemaResult, error) {
			return worker.SchemaResult{
				Databases: []string{"appdb"},
				Schemas:   []string{"public"},
				Tables: []worker.SchemaTable{
					{
						Schema: "public",
						Name:   "orders",
						Kind:   "table",
						Columns: []worker.SchemaColumn{
							{Name: "id", Type: "bigint", PrimaryKey: true},
							{Name: "status", Type: "varchar(32)"},
							{Name: "created_at", Type: "timestamp"},
						},
					},
				},
			}, nil
		},
		ExplainFn: func(_ context.Context, _ worker.ExplainParams) (worker.ExplainResult, error) {
			return worker.ExplainResult{
				PlanText: "Seq Scan on public.orders  (cost=0.00..4210.00 rows=90000 width=64)",
			}, nil
		},
		SlowSQLFn: func(_ context.Context, _ worker.SlowSQLParams) (worker.SlowSQLResult, error) {
			return worker.SlowSQLResult{
				Entries: []worker.SlowSQLEntry{
					{SQLDigest: "SELECT id FROM public.orders WHERE status = 'PAID'", ExecCount: 4, TotalTimeMs: 480, MaxTimeMs: 220, RowsExamined: 55000},
					{SQLDigest: "SELECT id FROM public.orders WHERE status = 'NEW'", ExecCount: 6, TotalTimeMs: 900, MaxTimeMs: 300, RowsExamined: 62000},
				},
			}, nil
		},
		QueryFn: func(_ context.Context, _ worker.QueryParams) (worker.QueryResult, error) {
			return worker.QueryResult{
				Columns: []string{"schema_name", "table_name", "row_estimate", "data_bytes", "index_bytes", "total_bytes", "dead_tuples", "bloat_pct"},
				Rows: [][]any{
					{"public", "orders", int64(120000), int64(40 * 1024 * 1024), int64(12 * 1024 * 1024), int64(52 * 1024 * 1024), int64(35000), float64(22.58)},
				},
			}, nil
		},
	}

	ts, _, _ := setupTestServerWithMock(t, mock)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Admin", "email": "admin@quesail.io", "password": "AdminPass123!",
	})
	if resp.StatusCode != http.StatusCreated && resp.StatusCode != http.StatusOK {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)
	token := boot.AccessToken

	// Create test asset
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/projects", token, map[string]any{
		"projectKey": "p3-proj", "projectName": "P3Proj", "description": "phase3",
	})
	if resp.StatusCode != http.StatusCreated && resp.StatusCode != http.StatusOK {
		t.Fatalf("create project failed: %d %s", resp.StatusCode, string(raw))
	}
	var projRes struct {
		Project db.Project `json:"project"`
	}
	_ = json.Unmarshal(raw, &projRes)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", token, map[string]any{
		"projectId": projRes.Project.ID,
		"assetKind": "database",
		"assetName": "PG-P3",
		"driverKey": "postgresql",
		"envTier":   "dev",
		"host":      "127.0.0.1",
		"port":      5432,
		"dbName":    "appdb",
		"username":  "postgres",
		"password":  "secret",
	})
	if resp.StatusCode != http.StatusCreated && resp.StatusCode != http.StatusOK {
		t.Fatalf("create asset failed: %d %s", resp.StatusCode, string(raw))
	}
	var assetOut struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &assetOut)
	assetRes := assetOut.Asset

	// 1. Test AI Chat optimize with auto Schema + EXPLAIN enrichment
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/chat", token, map[string]any{
		"assetId":    assetRes.ID,
		"database":   "appdb",
		"mode":       "optimize",
		"currentSql": "SELECT * FROM public.orders WHERE status = 'PAID' ORDER BY created_at DESC",
		"prompt":     "请帮我优化这条慢查询",
		"history": []map[string]string{
			{"role": "user", "content": "先看下表结构"},
			{"role": "assistant", "content": "好的"},
		},
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("ai/chat optimize failed: %d %s", resp.StatusCode, string(raw))
	}
	var chatOut struct {
		Reply        string        `json:"reply"`
		SuggestedSQL string        `json:"suggestedSql"`
		Context      aiContextMeta `json:"context"`
	}
	if err := json.Unmarshal(raw, &chatOut); err != nil {
		t.Fatalf("decode ai/chat response failed: %v", err)
	}
	if chatOut.Context.TablesCount == 0 || !chatOut.Context.HasExplain || !chatOut.Context.AutoEnriched {
		t.Fatalf("expected auto-enriched schema+explain context, got %+v", chatOut.Context)
	}
	if !strings.Contains(chatOut.Reply, "Seq Scan") {
		t.Fatalf("expected Seq Scan analysis in AI reply, got: %s", chatOut.Reply)
	}
	if !strings.Contains(chatOut.SuggestedSQL, "CREATE INDEX") {
		t.Fatalf("expected CREATE INDEX suggestion, got: %s", chatOut.SuggestedSQL)
	}

	// 2. Test Slow SQL Fingerprints
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/diagnostics/"+assetRes.ID+"/slow-fingerprints", token, nil)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("slow-fingerprints failed: %d %s", resp.StatusCode, string(raw))
	}
	var fpOut struct {
		Items []SlowSQLFingerprint `json:"items"`
	}
	_ = json.Unmarshal(raw, &fpOut)
	if len(fpOut.Items) != 1 || fpOut.Items[0].ExecCount != 10 {
		t.Fatalf("expected 1 merged fingerprint with execCount=10, got %+v", fpOut.Items)
	}

	// 3. Test Storage Stats
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/diagnostics/"+assetRes.ID+"/storage-stats?limit=10", token, nil)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("storage-stats failed: %d %s", resp.StatusCode, string(raw))
	}
	var stOut struct {
		Supported bool                     `json:"supported"`
		Summary   TableStorageStatsSummary `json:"summary"`
		Items     []TableStorageStatItem   `json:"items"`
	}
	_ = json.Unmarshal(raw, &stOut)
	if !stOut.Supported || stOut.Summary.TotalTables != 1 || stOut.Summary.HighBloatCount != 1 {
		t.Fatalf("unexpected storage-stats response: %+v", stOut)
	}
}
