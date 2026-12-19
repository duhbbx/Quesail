package httpapi

import (
	"encoding/json"
	"net/http"
	"testing"
)

func TestTrack1SQLKernelCustomPackAndFindUsages(t *testing.T) {
	ts, _, _ := setupTestServer(t)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Super Admin", "password": "AdminPass123!",
	})
	if resp.StatusCode != http.StatusCreated {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)
	token := boot.AccessToken

	// 1. Kernel status endpoint responds 200
	if r, body := doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/sql/kernel/status", token, nil); r.StatusCode != http.StatusOK {
		t.Fatalf("GET /api/v1/sql/kernel/status: got %d (%s)", r.StatusCode, string(body))
	}

	// 2. Custom lint rule pack GET/PUT roundtrip
	sampleYAML := "rules:\n  - id: custom-no-select-star\n    severity: warning\n"
	if r, body := doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/sql-lint/custom-pack", token, map[string]any{
		"yamlText": sampleYAML,
		"enabled":  true,
	}); r.StatusCode != http.StatusOK {
		t.Fatalf("PUT custom-pack: got %d (%s)", r.StatusCode, string(body))
	}
	rGet, rawGet := doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/sql-lint/custom-pack", token, nil)
	if rGet.StatusCode != http.StatusOK {
		t.Fatalf("GET custom-pack: got %d (%s)", rGet.StatusCode, string(rawGet))
	}
	var packResp struct {
		YAMLText string `json:"yamlText"`
		Enabled  bool   `json:"enabled"`
		CanEdit  bool   `json:"canEdit"`
	}
	if err := json.Unmarshal(rawGet, &packResp); err != nil {
		t.Fatalf("decode custom-pack: %v", err)
	}
	if !packResp.Enabled || !packResp.CanEdit || packResp.YAMLText == "" {
		t.Fatalf("unexpected custom-pack response: %+v", packResp)
	}

	// 3. Create dummy asset for find-usages
	rAsset, rawAsset := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", token, map[string]any{
		"assetName": "DummyPG",
		"assetKind": "database",
		"driverKey": "postgresql",
		"envTier":   "dev",
		"host":      "127.0.0.1",
		"port":      6399,
		"dbName":    "demo",
		"authMode":  "passwordless",
	})
	if rAsset.StatusCode != http.StatusCreated && rAsset.StatusCode != http.StatusOK {
		t.Fatalf("create asset: got %d (%s)", rAsset.StatusCode, string(rawAsset))
	}
	var assetResp struct {
		Asset struct {
			ID string `json:"id"`
		} `json:"asset"`
	}
	_ = json.Unmarshal(rawAsset, &assetResp)
	assetID := assetResp.Asset.ID
	if assetID == "" {
		t.Fatalf("empty asset id: %s", string(rawAsset))
	}

	// 4. Create saved query referencing orders_ledger
	if rQ, bodyQ := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/saved-queries", token, map[string]any{
		"title":      "Daily Orders Summary",
		"sql":        "SELECT user_id, COUNT(*) FROM public.orders_ledger GROUP BY user_id;",
		"assetId":    assetID,
		"visibility": "team",
	}); rQ.StatusCode != http.StatusCreated && rQ.StatusCode != http.StatusOK {
		t.Fatalf("create saved query: got %d (%s)", rQ.StatusCode, string(bodyQ))
	}

	// 5. Find usages should match saved query
	rFind, rawFind := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+assetID+"/find-usages", token, map[string]any{
		"objectName": "orders_ledger",
		"columnName": "user_id",
	})
	if rFind.StatusCode != http.StatusOK {
		t.Fatalf("find-usages: got %d (%s)", rFind.StatusCode, string(rawFind))
	}
	var findResp struct {
		TotalCount int               `json:"totalCount"`
		Usages     []objectUsageItem `json:"usages"`
	}
	if err := json.Unmarshal(rawFind, &findResp); err != nil {
		t.Fatalf("decode find-usages: %v", err)
	}
	if findResp.TotalCount < 1 || findResp.Usages[0].Source != "saved_query" {
		t.Fatalf("expected saved_query usage match, got: %+v", findResp)
	}

	// 6. Local file analytics SQL endpoint (in-memory SQLite)
	rAna, rawAna := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/file-analytics/query", token, map[string]any{
		"tables": []map[string]any{
			{
				"name":    "sales",
				"columns": []string{"region", "amount"},
				"rows": [][]any{
					{"east", 100},
					{"east", 50},
					{"west", 200},
				},
			},
		},
		"sql": "SELECT region, SUM(amount) AS total FROM sales GROUP BY region ORDER BY total DESC;",
	})
	if rAna.StatusCode != http.StatusOK {
		t.Fatalf("file-analytics: got %d (%s)", rAna.StatusCode, string(rawAna))
	}
	var anaResp struct {
		Columns  []string `json:"columns"`
		Rows     [][]any  `json:"rows"`
		RowCount int      `json:"rowCount"`
	}
	if err := json.Unmarshal(rawAna, &anaResp); err != nil {
		t.Fatalf("decode file-analytics: %v", err)
	}
	if anaResp.RowCount != 2 || anaResp.Rows[0][0] != "west" {
		t.Fatalf("unexpected analytics result: %+v", anaResp)
	}

	// 7. Reject DDL/DML in file analytics sandbox
	if rBad, bodyBad := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/file-analytics/query", token, map[string]any{
		"tables": []map[string]any{
			{"name": "sales", "columns": []string{"id"}, "rows": [][]any{{1}}},
		},
		"sql": "DROP TABLE sales;",
	}); rBad.StatusCode != http.StatusBadRequest {
		t.Fatalf("expected 400 for DROP in file-analytics, got %d (%s)", rBad.StatusCode, string(bodyBad))
	}
}
