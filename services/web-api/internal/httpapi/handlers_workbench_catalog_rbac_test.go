package httpapi

import (
	"context"
	"encoding/json"
	"net/http"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestWorkbenchCatalogScopedGrantRootConnectionExpansion(t *testing.T) {
	mockW := &worker.MockClient{
		CatalogFn: func(_ context.Context, p worker.CatalogParams) (worker.CatalogResult, error) {
			if p.Node == nil || p.Node.Kind == "" || p.Node.Kind == "connection" {
				return worker.CatalogResult{
					Nodes: []worker.CatalogNode{
						{Key: "conn:mongo", Kind: "database", Name: "admin", Database: "admin"},
						{Key: "conn:mongo", Kind: "database", Name: "appdb", Database: "appdb"},
						{Key: "conn:mongo", Kind: "database", Name: "config", Database: "config"},
						{Key: "conn:mongo", Kind: "database", Name: "local", Database: "local"},
						{Key: "conn:mongo", Kind: "serverAccounts", Name: "用户与权限"},
					},
				}, nil
			}
			if p.Node.Kind == "database" && p.Node.Name == "appdb" {
				return worker.CatalogResult{
					Nodes: []worker.CatalogNode{
						{Key: "conn:mongo", Kind: "mongoCollection", Name: "orders", Database: "appdb", Object: "orders", Detail: "collection"},
					},
				}, nil
			}
			return worker.CatalogResult{}, nil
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

	devRole, err := st.GetRoleByCode(context.Background(), "developer")
	if err != nil {
		t.Fatalf("GetRoleByCode: %v", err)
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
		"username": "devmongo", "displayName": "Mongo Dev", "email": "devmongo@quesail.io",
		"password": "DevStrong!2026", "mustResetPw": false, "roleIds": []string{devRole.ID},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create user failed (%d): %s", resp.StatusCode, string(raw))
	}
	var userOut struct {
		User db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &userOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
		"mode": "local", "username": "devmongo", "password": "DevStrong!2026",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("login failed (%d): %s", resp.StatusCode, string(raw))
	}
	var devTok struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &devTok)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/projects", boot.AccessToken, map[string]any{
		"projCode": "nosql", "projName": "NoSQL",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create project failed (%d): %s", resp.StatusCode, string(raw))
	}
	var projOut struct {
		Project db.Project `json:"project"`
	}
	_ = json.Unmarshal(raw, &projOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"projectId": projOut.Project.ID, "assetName": "OrbStack MongoDB 8 (Local)", "assetKind": "database",
		"driverKey": "mongodb", "envTier": "dev", "host": "127.0.0.1", "port": 27017, "dbName": "admin",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create asset failed (%d): %s", resp.StatusCode, string(raw))
	}
	var assetOut struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &assetOut)

	// Grant devmongo access only to database "appdb" (not default "admin").
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users/"+userOut.User.ID+"/grants", boot.AccessToken, map[string]any{
		"assetId":      assetOut.Asset.ID,
		"databaseName": "appdb",
		"schemaName":   "*",
		"accessMode":   "read",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("grant user db failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 1) Expanding root connection node with asset default database="admin" must succeed and filter down to appdb.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+assetOut.Asset.ID+"/catalog", devTok.AccessToken, map[string]any{
		"database": "admin",
		"node": map[string]any{
			"kind":     "connection",
			"name":     assetOut.Asset.AssetName,
			"database": "admin",
		},
	})
	if resp.StatusCode != 200 {
		t.Fatalf("expected 200 expanding root connection with scoped grant, got %d: %s", resp.StatusCode, string(raw))
	}
	var catOut worker.CatalogResult
	if err := json.Unmarshal(raw, &catOut); err != nil {
		t.Fatalf("unmarshal catalog: %v", err)
	}
	if len(catOut.Nodes) != 1 || catOut.Nodes[0].Name != "appdb" {
		t.Fatalf("expected only [appdb] after RBAC filtering, got %+v", catOut.Nodes)
	}

	// 2) Expanding ungranted database "admin" must be rejected with 403.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+assetOut.Asset.ID+"/catalog", devTok.AccessToken, map[string]any{
		"database": "admin",
		"node": map[string]any{
			"kind":     "database",
			"name":     "admin",
			"database": "admin",
		},
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 expanding ungranted admin db, got %d: %s", resp.StatusCode, string(raw))
	}

	// 3) Expanding granted database "appdb" must succeed and return mongoCollection nodes.
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+assetOut.Asset.ID+"/catalog", devTok.AccessToken, map[string]any{
		"database": "appdb",
		"node": map[string]any{
			"kind":     "database",
			"name":     "appdb",
			"database": "appdb",
		},
	})
	if resp.StatusCode != 200 {
		t.Fatalf("expected 200 expanding granted appdb, got %d: %s", resp.StatusCode, string(raw))
	}
	catOut = worker.CatalogResult{}
	if err := json.Unmarshal(raw, &catOut); err != nil {
		t.Fatalf("unmarshal appdb catalog: %v", err)
	}
	if len(catOut.Nodes) != 1 || catOut.Nodes[0].Kind != "mongoCollection" || catOut.Nodes[0].Name != "orders" {
		t.Fatalf("expected [mongoCollection orders], got %+v", catOut.Nodes)
	}

	// 4) Listing assets as devmongo must sanitize dbName from "admin" to granted "appdb".
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/assets", devTok.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("list assets failed (%d): %s", resp.StatusCode, string(raw))
	}
	var assetsOut struct {
		Items []db.Asset `json:"items"`
	}
	if err := json.Unmarshal(raw, &assetsOut); err != nil {
		t.Fatalf("unmarshal assets: %v", err)
	}
	if len(assetsOut.Items) != 1 || assetsOut.Items[0].DBName != "appdb" {
		t.Fatalf("expected sanitized dbName=\"appdb\", got %+v", assetsOut.Items)
	}
}
