package httpapi

import (
	"context"
	"encoding/json"
	"net/http"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestP1SyncRewriteDslAndTableChildBatch(t *testing.T) {
	var capturedBatch worker.TableChildBatchParams
	mockW := &worker.MockClient{
		TableChildBatchFn: func(_ context.Context, p worker.TableChildBatchParams) (worker.TableChildBatchResult, error) {
			capturedBatch = p
			res := worker.TableChildBatchResult{OK: true, Action: p.Action, Kind: p.Kind, Table: p.Table, Count: len(p.Names)}
			if p.Action == "drop" {
				res.Removed = p.Names
			} else {
				res.SQL = "CREATE INDEX idx_a ON orders(a);"
			}
			return res, nil
		},
	}

	ts, _, _ := setupTestServerWithMock(t, mockW)
	token, devID, prodID := bootstrapAndCreateTwoAssets(t, ts, false, "prod")
	client := ts.Client()

	// 1. Rewrite packs GET/PUT
	resp, raw := doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/sql/rewrite-packs", token, map[string]any{
		"packs": []map[string]any{{
			"id":            "pack-1",
			"name":          "Oracle->PG",
			"sourceDialect": "oracle",
			"targetDialect": "postgresql",
			"content":       `{"name":"test","rules":[]}`,
		}},
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("PUT rewrite-packs failed (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/sql/rewrite-packs", token, nil)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("GET rewrite-packs failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 2. Dialect manifests GET
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/sql/dialect-manifests", token, nil)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("GET dialect-manifests failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 3. Table-child batch DDL create (allowed on prod with readOnly=true)
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+prodID+"/table-child-batch", token, map[string]any{
		"table":  "orders",
		"kind":   "index",
		"names":  []string{"idx_a", "idx_b"},
		"action": "ddl_create",
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("batch ddl_create failed (%d): %s", resp.StatusCode, string(raw))
	}
	if !capturedBatch.Profile.ReadOnly || capturedBatch.Action != "ddl_create" || len(capturedBatch.Names) != 2 {
		t.Fatalf("unexpected batch ddl_create params: %+v", capturedBatch)
	}

	// 4. Table-child batch drop MUST be blocked on prod
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+prodID+"/table-child-batch", token, map[string]any{
		"table":  "orders",
		"kind":   "index",
		"names":  []string{"idx_a", "idx_b"},
		"action": "drop",
	})
	if resp.StatusCode != http.StatusForbidden {
		t.Fatalf("expected 403 for prod batch drop, got (%d): %s", resp.StatusCode, string(raw))
	}

	// 5. Table-child batch drop allowed on dev
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+devID+"/table-child-batch", token, map[string]any{
		"table":  "orders",
		"kind":   "index",
		"names":  []string{"idx_a", "idx_b"},
		"action": "drop",
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("dev batch drop failed (%d): %s", resp.StatusCode, string(raw))
	}
	var dropOut worker.TableChildBatchResult
	_ = json.Unmarshal(raw, &dropOut)
	if len(dropOut.Removed) != 2 || capturedBatch.Profile.ReadOnly {
		t.Fatalf("unexpected dev batch drop result: %+v", dropOut)
	}
}
