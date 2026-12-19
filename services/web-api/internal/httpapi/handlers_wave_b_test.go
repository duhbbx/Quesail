package httpapi

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func TestWaveBEndpoints(t *testing.T) {
	ts, _, _ := setupTestServer(t)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Super Admin", "password": "AdminPass123!",
	})
	if resp.StatusCode != http.StatusCreated {
		t.Fatalf("bootstrap failed: %d %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)
	token := boot.AccessToken

	// 1. AI Runbooks
	if r, b := doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/ai/runbooks/templates", token, nil); r.StatusCode != http.StatusOK || !strings.Contains(string(b), "cpu_spike_triage") {
		t.Fatalf("runbook templates failed: %d %s", r.StatusCode, string(b))
	}
	if r, b := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/ai/runbooks/execute-step", token, map[string]any{
		"stepId": "s4", "action": "draft_ticket", "sql": "SELECT * FROM orders",
	}); r.StatusCode != http.StatusOK || !strings.Contains(string(b), "awaiting_human") {
		t.Fatalf("runbook step failed: %d %s", r.StatusCode, string(b))
	}

	// 2. BI Dashboards + Text-to-Dashboard
	rGen, rawGen := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/bi/dashboards/generate", token, map[string]any{
		"prompt": "GMV Executive Board", "table": "orders",
	})
	if rGen.StatusCode != http.StatusOK || !strings.Contains(string(rawGen), "GMV Executive Board") {
		t.Fatalf("generate dashboard failed: %d %s", rGen.StatusCode, string(rawGen))
	}
	var genOut struct {
		Item BIDashboard `json:"item"`
	}
	_ = json.Unmarshal(rawGen, &genOut)
	if r, b := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/bi/dashboards", token, genOut.Item); r.StatusCode != http.StatusOK {
		t.Fatalf("save dashboard failed: %d %s", r.StatusCode, string(b))
	}

	// 3. Subset & Mask preview
	rAsset, rawAsset := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", token, map[string]any{
		"assetName": "ProdCH", "assetKind": "database", "driverKey": "clickhouse",
		"envTier": "prod", "host": "127.0.0.1", "port": 6399, "dbName": "default", "authMode": "passwordless",
	})
	var assetOut struct {
		Asset struct{ ID string `json:"id"` } `json:"asset"`
	}
	_ = json.Unmarshal(rawAsset, &assetOut)
	if rAsset.StatusCode != http.StatusCreated && rAsset.StatusCode != http.StatusOK {
		t.Fatalf("create asset failed: %d %s", rAsset.StatusCode, string(rawAsset))
	}
	if r, b := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/subset-mask/preview", token, map[string]any{
		"sourceAssetId": assetOut.Asset.ID, "tables": []string{"users"}, "sampleRatio": 0.1,
	}); r.StatusCode != http.StatusOK || !strings.Contains(string(b), "generatedSql") {
		t.Fatalf("subset mask preview failed: %d %s", r.StatusCode, string(b))
	}

	// 4. Data Lake S3 ListObjectsV2 against mock server
	mockS3 := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if !strings.HasPrefix(r.Header.Get("Authorization"), "AWS4-HMAC-SHA256") {
			t.Errorf("missing SigV4 header: %q", r.Header.Get("Authorization"))
		}
		w.Header().Set("Content-Type", "application/xml")
		_, _ = w.Write([]byte(`<?xml version="1.0" encoding="UTF-8"?>
<ListBucketResult><Contents><Key>events/2026/part-0.parquet</Key><Size>1024</Size><LastModified>2026-12-19T00:00:00Z</LastModified></Contents></ListBucketResult>`))
	}))
	defer mockS3.Close()

	rConn, rawConn := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/datalake/connections", token, map[string]any{
		"name": "LocalMinIO", "endpoint": mockS3.URL, "region": "us-east-1", "bucket": "lake",
		"accessKey": "AKIA", "secretKey": "SECRET", "usePathStyle": true,
	})
	if rConn.StatusCode != http.StatusOK {
		t.Fatalf("save datalake conn failed: %d %s", rConn.StatusCode, string(rawConn))
	}
	var connOut struct {
		Item DataLakeConnection `json:"item"`
	}
	_ = json.Unmarshal(rawConn, &connOut)
	if r, b := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/datalake/"+connOut.Item.ID+"/list", token, map[string]any{
		"prefix": "events/",
	}); r.StatusCode != http.StatusOK || !strings.Contains(string(b), "part-0.parquet") {
		t.Fatalf("datalake list failed: %d %s", r.StatusCode, string(b))
	}
	if r, b := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/datalake/"+connOut.Item.ID+"/query", token, map[string]any{
		"sql": "SELECT * FROM read_parquet('s3://lake/events/2026/part-0.parquet') LIMIT 10;",
	}); r.StatusCode != http.StatusOK || !strings.Contains(string(b), "duckdb_sql_ready") {
		t.Fatalf("datalake query failed: %d %s", r.StatusCode, string(b))
	}

	// 5. OLAP engine detection
	if detectOlapEngine("clickhouse") != "clickhouse" || detectOlapEngine("starrocks") != "starrocks" || detectOlapEngine("doris") != "doris" {
		t.Fatalf("unexpected OLAP engine detection")
	}
}
