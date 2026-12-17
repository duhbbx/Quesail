package httpapi

import (
	"context"
	"encoding/json"
	"net/http"
	"strings"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/auth"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestPhase4SsoPolicyRlsClsAndComplianceAudit(t *testing.T) {
	var capturedFilter string
	mock := &worker.MockClient{
		TableDataFn: func(_ context.Context, p worker.TableDataParams) (worker.TableDataResult, error) {
			capturedFilter = p.FilterExpression
			return worker.TableDataResult{
				Columns: []string{"id", "owner_user", "salary", "phone"},
				Rows: [][]any{
					{int64(1), "alice", int64(32000), "13800001111"},
				},
				Editable: true,
			}, nil
		},
	}

	ts, _, _ := setupTestServerWithMock(t, mock)
	client := ts.Client()

	// Bootstrap super admin
	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Admin", "email": "admin@quesail.io", "password": "AdminPass123!",
	})
	if resp.StatusCode != http.StatusCreated && resp.StatusCode != http.StatusOK {
		t.Fatalf("bootstrap failed: %d %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)
	adminTok := boot.AccessToken

	// 1. Configure Auth Providers & check Public SSO Discovery strips ClientSecret
	resp, raw = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/auth/providers", adminTok, auth.ProviderConfig{
		LDAP: auth.LDAPConfig{
			Enabled:     true,
			Host:        "ldap.corp.local",
			Port:        636,
			UseTLS:      true,
			DefaultRole: "dev_reader",
		},
		OIDC: auth.OIDCConfig{
			Enabled:      true,
			Issuer:       "https://sso.corp.local/oauth2",
			ClientID:     "quesail-web",
			ClientSecret: "super-top-secret-client-val",
			RedirectURI:  "https://quesail.corp.local/login",
		},
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("put providers failed: %d %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/auth/providers/public", "", nil)
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("public providers failed: %d %s", resp.StatusCode, string(raw))
	}
	if strings.Contains(string(raw), "super-top-secret") {
		t.Fatalf("public providers leaked clientSecret!")
	}
	var pubOut struct {
		LDAPEnabled      bool   `json:"ldapEnabled"`
		OIDCEnabled      bool   `json:"oidcEnabled"`
		OIDCAuthorizeURL string `json:"oidcAuthorizeUrl"`
	}
	_ = json.Unmarshal(raw, &pubOut)
	if !pubOut.LDAPEnabled || !pubOut.OIDCEnabled || pubOut.OIDCAuthorizeURL != "https://sso.corp.local/oauth2/authorize" {
		t.Fatalf("unexpected public providers response: %+v", pubOut)
	}

	// 2. Create dev user "alice" & database asset & grant access
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/projects", adminTok, map[string]any{
		"projectKey": "p4-proj", "projectName": "Phase4Proj",
	})
	var projOut struct {
		Project db.Project `json:"project"`
	}
	_ = json.Unmarshal(raw, &projOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", adminTok, map[string]any{
		"projectId": projOut.Project.ID,
		"assetKind": "database",
		"assetName": "HR-PG",
		"driverKey": "postgresql",
		"envTier":   "dev",
		"host":      "127.0.0.1",
		"port":      5432,
		"dbName":    "hrdb",
		"username":  "postgres",
		"password":  "secret",
	})
	var assetOut struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &assetOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/roles", adminTok, map[string]any{
		"roleCode": "hr_reader", "roleName": "HR Reader",
		"perms": map[string]any{"menus": []string{"workbench"}, "capabilities": []string{"query:read"}},
	})
	if resp.StatusCode != http.StatusCreated && resp.StatusCode != http.StatusOK {
		t.Fatalf("create role failed: %d %s", resp.StatusCode, string(raw))
	}
	var roleOut struct {
		Role struct {
			ID string `json:"id"`
		} `json:"role"`
	}
	_ = json.Unmarshal(raw, &roleOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", adminTok, map[string]any{
		"username":    "alice",
		"displayName": "Alice",
		"email":       "alice@quesail.io",
		"password":    "AlicePass123!",
		"mustResetPw": false,
		"roleIds":     []string{roleOut.Role.ID},
	})
	if resp.StatusCode != http.StatusCreated && resp.StatusCode != http.StatusOK {
		t.Fatalf("create user alice failed: %d %s", resp.StatusCode, string(raw))
	}
	var aliceOut struct {
		User db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &aliceOut)

	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users/"+aliceOut.User.ID+"/grants", adminTok, map[string]any{
		"assetId":      assetOut.Asset.ID,
		"databaseName": "hrdb",
		"accessMode":   "read",
	})
	if resp.StatusCode != http.StatusCreated && resp.StatusCode != http.StatusOK {
		t.Fatalf("grant user failed: %d", resp.StatusCode)
	}

	// 3. Create RLS + CLS Policy for user alice
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/security/data-policies", adminTok, map[string]any{
		"name":          "Alice HR RLS & CLS",
		"assetId":       assetOut.Asset.ID,
		"databaseName":  "hrdb",
		"schemaName":    "public",
		"tableName":     "employees",
		"subjectType":   "user",
		"subjectId":     "alice",
		"deniedColumns": []string{"salary"},
		"rowFilterExpr": "owner_user = '{{username}}'",
		"enabled":       true,
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("save data access policy failed: %d %s", resp.StatusCode, string(raw))
	}

	// Login as alice & fetch table data
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
		"username": "alice", "password": "AlicePass123!", "authSource": "local",
	})
	var aliceLogin struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &aliceLogin)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+assetOut.Asset.ID+"/table-data", aliceLogin.AccessToken, map[string]any{
		"database": "hrdb",
		"schema":   "public",
		"table":    "employees",
		"pageSize": 20,
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("alice table-data failed: %d %s", resp.StatusCode, string(raw))
	}
	if capturedFilter != "owner_user = 'alice'" {
		t.Fatalf("expected RLS FilterExpression \"owner_user = 'alice'\", got %q", capturedFilter)
	}
	if !strings.Contains(string(raw), "[DENIED: 无列访问权限]") {
		t.Fatalf("expected CLS denied column mask in response, got %s", string(raw))
	}

	// 4. Compliance Report (JSON + CSV + Watermark Trace)
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/audit/compliance-report?format=json", adminTok, nil)
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), `"totalEvents"`) {
		t.Fatalf("compliance json failed: %d %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/audit/compliance-report?format=csv", adminTok, nil)
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "用户名") {
		t.Fatalf("compliance csv failed: %d", resp.StatusCode)
	}
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/audit/watermark-trace?q=alice%20127.0.0.1", adminTok, nil)
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "alice") {
		t.Fatalf("watermark trace failed: %d %s", resp.StatusCode, string(raw))
	}

	// 5. Security Policy IP allowlist blocks non-matching X-Forwarded-For while allowing 127.0.0.1
	resp, raw = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/security/policy", adminTok, map[string]any{
		"ipAllowlistEnabled":     true,
		"ipAllowlistCidrs":       []string{"127.0.0.1/32"},
		"exportRateLimitPerHour": 5,
		"maxQueryRowsAlert":      10000,
	})
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("save security policy failed: %d %s", resp.StatusCode, string(raw))
	}
	req, _ := http.NewRequest(http.MethodGet, ts.URL+"/api/v1/security/policy", nil)
	req.Header.Set("Authorization", "Bearer "+adminTok)
	req.Header.Set("X-Forwarded-For", "198.51.100.77")
	blockResp, err := client.Do(req)
	if err != nil {
		t.Fatalf("blocked req error: %v", err)
	}
	_ = blockResp.Body.Close()
	if blockResp.StatusCode != http.StatusForbidden {
		t.Fatalf("expected 403 ip_not_allowed for 198.51.100.77, got %d", blockResp.StatusCode)
	}
}
