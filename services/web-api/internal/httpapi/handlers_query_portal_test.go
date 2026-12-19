package httpapi

import (
	"encoding/json"
	"net/http"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestQueryPortalMetaAndReadOnlyShares(t *testing.T) {
	ts, _, _ := setupTestServerWithMock(t, &worker.MockClient{})
	token, _, _ := bootstrapAndCreateTwoAssets(t, ts, false, "dev")
	client := ts.Client()

	// 1. Save folder + param specs + v1 SQL
	resp, raw := doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/query-library/q1/meta", token, map[string]any{
		"folder": "运营报表 / 订单",
		"paramSpecs": []map[string]any{
			{"name": "region", "label": "大区", "type": "select", "options": []string{"CN", "US"}, "defaultValue": "CN"},
		},
		"sql":  "SELECT * FROM orders WHERE region = :region;",
		"note": "init",
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("save meta v1 failed (%d): %s", resp.StatusCode, string(raw))
	}
	// Saving identical SQL does NOT duplicate revision
	resp, raw = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/query-library/q1/meta", token, map[string]any{
		"sql": "SELECT * FROM orders WHERE region = :region;",
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("save meta dup failed (%d): %s", resp.StatusCode, string(raw))
	}
	// Saving modified SQL appends v2
	resp, raw = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/query-library/q1/meta", token, map[string]any{
		"sql": "SELECT id, amount FROM orders WHERE region = :region;",
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("save meta v2 failed (%d): %s", resp.StatusCode, string(raw))
	}
	var metaOut struct {
		Item QueryLibraryMeta `json:"item"`
	}
	_ = json.Unmarshal(raw, &metaOut)
	if metaOut.Item.Folder != "运营报表/订单" || len(metaOut.Item.Revisions) != 2 || len(metaOut.Item.ParamSpecs) != 1 {
		t.Fatalf("unexpected meta item: %+v", metaOut.Item)
	}

	// 2. Create controlled read-only share snapshot
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/shares", token, map[string]any{
		"kind":      "query_result",
		"title":     "订单汇总快照",
		"assetName": "PG Dev",
		"envTier":   "dev",
		"ttlHours":  24,
		"payload": map[string]any{
			"columns":     []string{"id", "amount"},
			"columnTypes": []string{"INT", "NUMERIC"},
			"rows":        [][]any{{1, 99.5}},
		},
	})
	if resp.StatusCode != http.StatusCreated {
		t.Fatalf("create share failed (%d): %s", resp.StatusCode, string(raw))
	}
	var created struct {
		Share ReadOnlyShareRecord `json:"share"`
	}
	_ = json.Unmarshal(raw, &created)
	if created.Share.ID == "" {
		t.Fatalf("empty share id: %s", string(raw))
	}

	// 3. View share succeeds
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/shares/"+created.Share.ID, token, nil)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("get share failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 4. Revoke share then view returns 410 Gone
	resp, raw = doJSON(t, client, http.MethodDelete, ts.URL+"/api/v1/shares/"+created.Share.ID, token, nil)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("revoke share failed (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/shares/"+created.Share.ID, token, nil)
	if resp.StatusCode != http.StatusGone {
		t.Fatalf("expected 410 after revoke, got %d: %s", resp.StatusCode, string(raw))
	}
}
