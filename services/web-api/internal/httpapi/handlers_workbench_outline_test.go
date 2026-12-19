package httpapi

import (
	"context"
	"encoding/json"
	"net/http"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestWorkbenchOutlineSQL(t *testing.T) {
	var gotParams worker.OutlineSQLParams
	mockCalls := 0
	mockW := &worker.MockClient{
		OutlineSQLFn: func(_ context.Context, p worker.OutlineSQLParams) (worker.OutlineSQLResult, error) {
			mockCalls++
			gotParams = p
			return worker.OutlineSQLResult{
				Roots: []worker.OutlineSQLNode{
					{
						Label:   "SELECT users",
						Begin:   0,
						End:     25,
						Line:    1,
						EndLine: 2,
						Children: []worker.OutlineSQLNode{
							{Label: "WHERE", Begin: 14, End: 24, Line: 2, EndLine: 2},
						},
					},
				},
				Folds: []worker.OutlineSQLFold{
					{StartLine: 1, EndLine: 2, Kind: "statement", Label: "SELECT"},
				},
			}, nil
		},
	}

	ts, _, _ := setupTestServerWithMock(t, mockW)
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

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"name": "PG Dev", "assetKind": "database", "driverKey": "postgresql", "env": "dev",
		"host": "127.0.0.1", "port": 5432, "dbName": "app", "username": "pg", "passwordMode": "passwordless",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create asset failed (%d): %s", resp.StatusCode, string(raw))
	}
	var assetOut struct {
		Asset struct {
			ID string `json:"id"`
		} `json:"asset"`
	}
	_ = json.Unmarshal(raw, &assetOut)
	if assetOut.Asset.ID == "" {
		t.Fatalf("empty asset id: %s", string(raw))
	}

	// Empty SQL short-circuits with 200 and empty roots without invoking worker.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+assetOut.Asset.ID+"/outline-sql", boot.AccessToken, map[string]any{
		"sql": "   \n  ",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("empty outline failed (%d): %s", resp.StatusCode, string(raw))
	}
	if mockCalls != 0 {
		t.Fatalf("expected 0 worker calls for empty SQL, got %d", mockCalls)
	}
	var emptyOut worker.OutlineSQLResult
	if err := json.Unmarshal(raw, &emptyOut); err != nil {
		t.Fatalf("decode empty outline: %v", err)
	}
	if emptyOut.Roots == nil || len(emptyOut.Roots) != 0 {
		t.Fatalf("expected empty non-nil roots, got: %s", string(raw))
	}

	// Non-empty SQL forwards asset driverKey fallback and returns hierarchy.
	const script = "SELECT * FROM users\nWHERE id = 1;"
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+assetOut.Asset.ID+"/outline-sql", boot.AccessToken, map[string]any{
		"sql": script,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("outline failed (%d): %s", resp.StatusCode, string(raw))
	}
	if mockCalls != 1 {
		t.Fatalf("expected 1 worker call, got %d", mockCalls)
	}
	if gotParams.Driver != "postgresql" || gotParams.SQL != script {
		t.Fatalf("unexpected worker params: %+v", gotParams)
	}
	var out worker.OutlineSQLResult
	if err := json.Unmarshal(raw, &out); err != nil {
		t.Fatalf("decode outline: %v", err)
	}
	if len(out.Roots) != 1 || len(out.Roots[0].Children) != 1 || out.Roots[0].Children[0].Label != "WHERE" {
		t.Fatalf("unexpected outline payload: %s", string(raw))
	}
	if len(out.Folds) != 1 || out.Folds[0].StartLine != 1 || out.Folds[0].EndLine != 2 {
		t.Fatalf("unexpected folds payload: %s", string(raw))
	}
}
