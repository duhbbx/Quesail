package httpapi

import (
	"encoding/base64"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

func TestRewriteSQLWithRLS(t *testing.T) {
	actor := &rbac.Principal{
		User:  db.User{ID: "u-100", Username: "alice", Email: "alice@example.com"},
		Roles: []db.Role{{RoleCode: "analyst", RoleName: "Analyst"}},
	}
	policies := []RLSPolicy{
		{
			ID:        "rls-1",
			Name:      "tenant-isolation",
			Enabled:   true,
			TableName: "orders",
			Roles:     []string{"analyst"},
			Predicate: "tenant_id = {{user.id}} AND owner = {{user.username}}",
		},
	}
	out, applied := RewriteSQLWithRLS("SELECT id, amount FROM orders WHERE status = 'PAID'", "asset-1", actor, policies)
	if len(applied) != 1 || applied[0] != "tenant-isolation" {
		t.Fatalf("expected policy applied, got %v", applied)
	}
	if !strings.Contains(out, "tenant_id = 'u-100' AND owner = 'alice'") {
		t.Fatalf("unexpected rewritten SQL: %s", out)
	}

	// SuperAdmin bypasses RLS
	admin := &rbac.Principal{IsSuperAdmin: true, User: db.User{ID: "root", Username: "admin"}}
	unchanged, appliedAdmin := RewriteSQLWithRLS("SELECT * FROM orders", "asset-1", admin, policies)
	if len(appliedAdmin) != 0 || unchanged != "SELECT * FROM orders" {
		t.Fatalf("superadmin should bypass RLS, got %q (%v)", unchanged, appliedAdmin)
	}
}

func TestWaveAEndpoints(t *testing.T) {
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

	// 1. Notebook CRUD
	rNb, rawNb := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/notebooks", token, map[string]any{
		"title":  "Daily GMV Review",
		"shared": true,
		"cells": []map[string]any{
			{"kind": "markdown", "content": "# Overview"},
			{"kind": "sql", "content": "SELECT region, SUM(amount) AS total_amt FROM orders_fact GROUP BY region;"},
		},
	})
	if rNb.StatusCode != http.StatusOK {
		t.Fatalf("save notebook failed: %d %s", rNb.StatusCode, string(rawNb))
	}
	var nbOut struct {
		Item SQLNotebook `json:"item"`
	}
	_ = json.Unmarshal(rawNb, &nbOut)
	if nbOut.Item.ID == "" {
		t.Fatalf("empty notebook id: %s", string(rawNb))
	}

	// 2. Column lineage & blast radius
	rAsset, rawAsset := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", token, map[string]any{
		"assetName": "LineagePG", "assetKind": "database", "driverKey": "postgresql",
		"envTier": "dev", "host": "127.0.0.1", "port": 6399, "dbName": "demo", "authMode": "passwordless",
	})
	if rAsset.StatusCode != http.StatusCreated && rAsset.StatusCode != http.StatusOK {
		t.Fatalf("create asset failed: %d %s", rAsset.StatusCode, string(rawAsset))
	}
	var assetOut struct {
		Asset struct{ ID string `json:"id"` } `json:"asset"`
	}
	_ = json.Unmarshal(rawAsset, &assetOut)
	rLin, rawLin := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+assetOut.Asset.ID+"/column-lineage", token, map[string]any{
		"tableName": "orders_fact", "columnName": "amount",
	})
	if rLin.StatusCode != http.StatusOK {
		t.Fatalf("column-lineage failed: %d %s", rLin.StatusCode, string(rawLin))
	}
	if !strings.Contains(string(rawLin), "Daily GMV Review") {
		t.Fatalf("expected notebook consumer in column lineage: %s", string(rawLin))
	}

	// 3. Mock GitHub server for Query Library Git Sync
	mockGit := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		if strings.Contains(r.URL.Path, "queries/daily_orders.sql") {
			_ = json.NewEncoder(w).Encode(map[string]any{
				"content":  base64.StdEncoding.EncodeToString([]byte("SELECT COUNT(*) FROM orders_fact;")),
				"encoding": "base64",
				"sha":      "abc123",
			})
			return
		}
		_ = json.NewEncoder(w).Encode([]map[string]any{
			{"name": "daily_orders.sql", "path": "queries/daily_orders.sql", "sha": "abc123"},
		})
	}))
	defer mockGit.Close()

	if r, b := doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/query-library/git-config", token, map[string]any{
		"enabled": true, "provider": "github", "repo": "org/sql-repo", "branch": "main",
		"pathPrefix": "queries", "apiBaseUrl": mockGit.URL, "token": "ghp_dummy",
	}); r.StatusCode != http.StatusOK {
		t.Fatalf("put git config failed: %d %s", r.StatusCode, string(b))
	}
	rSync, rawSync := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/query-library/git-sync", token, map[string]any{
		"action": "pull",
	})
	if rSync.StatusCode != http.StatusOK || !strings.Contains(string(rawSync), "daily_orders.sql") {
		t.Fatalf("git sync pull failed: %d %s", rSync.StatusCode, string(rawSync))
	}

	// 4. RLS policies + preview
	if r, b := doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/governance/rls-policies", token, map[string]any{
		"items": []map[string]any{{
			"name": "orders-owner", "enabled": true, "tableName": "orders_fact",
			"predicate": "created_by = {{user.username}}",
		}},
	}); r.StatusCode != http.StatusOK {
		t.Fatalf("put rls failed: %d %s", r.StatusCode, string(b))
	}
	rPrev, rawPrev := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/governance/rls-policies/preview", token, map[string]any{
		"sql": "SELECT * FROM orders_fact;", "asRole": "analyst",
	})
	if rPrev.StatusCode != http.StatusOK || !strings.Contains(string(rawPrev), "created_by = 'admin'") {
		t.Fatalf("rls preview failed: %d %s", rPrev.StatusCode, string(rawPrev))
	}

	// 5. UEBA config & Compliance report
	if r, b := doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/security/ueba/config", token, nil); r.StatusCode != http.StatusOK {
		t.Fatalf("get ueba config failed: %d %s", r.StatusCode, string(b))
	}
	rComp, rawComp := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/compliance/reports/generate", token, map[string]any{
		"standard": "mlps2", "days": 30,
	})
	if rComp.StatusCode != http.StatusOK || !strings.Contains(string(rawComp), "AC-01") {
		t.Fatalf("compliance report failed: %d %s", rComp.StatusCode, string(rawComp))
	}
}
