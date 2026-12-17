package httpapi

import (
	"context"
	"encoding/json"
	"net/http"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestGlobalObjectSearchWithRBAC(t *testing.T) {
	mock := &worker.MockClient{}
	mock.SchemaFn = func(ctx context.Context, p worker.SchemaParams) (worker.SchemaResult, error) {
		return worker.SchemaResult{
			Databases: []string{"app_db"},
			Schemas:   []string{"public", "secret"},
			Tables: []worker.SchemaTable{
				{
					Schema:  "public",
					Name:    "orders",
					Kind:    "table",
					Comment: "订单主表",
					Columns: []worker.SchemaColumn{
						{Name: "order_id", Type: "bigint", PrimaryKey: true},
						{Name: "customer_phone", Type: "varchar(32)"},
					},
				},
				{
					Schema:  "secret",
					Name:    "payroll_salary",
					Kind:    "table",
					Comment: "薪酬保密表",
					Columns: []worker.SchemaColumn{
						{Name: "salary_cents", Type: "bigint"},
					},
				},
			},
		}, nil
	}
	ts, st, _ := setupTestServerWithMock(t, mock)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Admin", "email": "admin@quesail.io", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/projects", boot.AccessToken, map[string]any{
		"projectKey": "search-proj", "projectName": "Search Project", "description": "test",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create project failed (%d): %s", resp.StatusCode, string(raw))
	}
	var projOut struct {
		Project struct {
			ID string `json:"id"`
		} `json:"project"`
	}
	_ = json.Unmarshal(raw, &projOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"projectId": projOut.Project.ID,
		"assetKind": "database",
		"assetName": "SearchPG",
		"driverKey": "postgresql",
		"host":      "127.0.0.1",
		"port":      5432,
		"dbName":    "app_db",
		"username":  "postgres",
		"password":  "secret",
		"envTier":   "dev",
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

	// Create normal user granted ONLY public schema on SearchPG.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/roles", boot.AccessToken, map[string]any{
		"roleCode": "search_dev", "roleName": "Search Dev",
		"perms": map[string]any{"menus": []string{"workbench"}, "capabilities": []string{"query:read"}},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create role failed (%d): %s", resp.StatusCode, string(raw))
	}
	var roleOut struct {
		Role struct {
			ID string `json:"id"`
		} `json:"role"`
	}
	_ = json.Unmarshal(raw, &roleOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
		"username": "search_u1", "displayName": "Search U1", "email": "su1@quesail.io",
		"password": "DevStrong!2026", "mustResetPw": false, "roleIds": []string{roleOut.Role.ID},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create user failed (%d): %s", resp.StatusCode, string(raw))
	}
	var userOut struct {
		User struct {
			ID string `json:"id"`
		} `json:"user"`
	}
	_ = json.Unmarshal(raw, &userOut)

	_, err := st.CreateUserAssetGrant(context.Background(), db.UserAssetGrant{
		ID:           db.NewUUIDv7(),
		UserID:       userOut.User.ID,
		AssetID:      assetOut.Asset.ID,
		DatabaseName: "app_db",
		SchemaName:   "public",
		AccessMode:   "read",
		GrantedBy:    "admin",
	})
	if err != nil {
		t.Fatalf("grant failed: %v", err)
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
		"mode": "local", "username": "search_u1", "password": "DevStrong!2026",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("login failed (%d): %s", resp.StatusCode, string(raw))
	}
	var tok struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &tok)

	// Authorized search matches "phone" in public.orders.
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/workbench/search?q=phone", tok.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("search phone failed (%d): %s", resp.StatusCode, string(raw))
	}
	var sRes struct {
		Items []GlobalSearchItem `json:"items"`
	}
	_ = json.Unmarshal(raw, &sRes)
	if len(sRes.Items) != 1 || sRes.Items[0].Name != "customer_phone" {
		t.Fatalf("unexpected phone search result: %+v", sRes.Items)
	}

	// Restricted schema table "payroll_salary" must NEVER be returned to search_u1.
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/workbench/search?q=salary", tok.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("search salary failed (%d): %s", resp.StatusCode, string(raw))
	}
	sRes.Items = nil
	_ = json.Unmarshal(raw, &sRes)
	if len(sRes.Items) != 0 {
		t.Fatalf("expected restricted secret schema to be filtered out, got %+v", sRes.Items)
	}
}
