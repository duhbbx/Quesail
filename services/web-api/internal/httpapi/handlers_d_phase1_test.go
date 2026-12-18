package httpapi

import (
	"context"
	"encoding/json"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestDPhase1AuditChainSIEMPIIScheduleMFAAndOpenAPI(t *testing.T) {
	mock := &worker.MockClient{
		SchemaFn: func(_ context.Context, _ worker.SchemaParams) (worker.SchemaResult, error) {
			return worker.SchemaResult{
				Tables: []worker.SchemaTable{
					{
						Schema: "public",
						Name:   "customers",
						Columns: []worker.SchemaColumn{
							{Name: "id", Type: "BIGINT", PrimaryKey: true},
							{Name: "phone_number", Type: "VARCHAR(32)"},
							{Name: "id_card_no", Type: "VARCHAR(32)"},
						},
					},
				},
			}, nil
		},
		QueryFn: func(_ context.Context, p worker.QueryParams) (worker.QueryResult, error) {
			return worker.QueryResult{
				Columns: []string{"id", "phone_number", "id_card_no"},
				Rows: [][]any{
					{1, "13800138000", "110101199003071234"},
				},
			}, nil
		},
		TableDetailFn: func(_ context.Context, _ worker.TableDetailParams) (worker.TableDetailResult, error) {
			return worker.TableDetailResult{Exists: true, DDL: `CREATE TABLE "public"."orders" ("id" BIGINT PRIMARY KEY);`}, nil
		},
	}

	ts, _, _ := setupTestServerWithMock(t, mock)
	client := ts.Client()

	// 1. Bootstrap super-admin
	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "secadmin", "displayName": "Sec Admin", "email": "sec@quesail.io", "password": "SecPass#Strong2026",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	// 2. Verify tamper-evident audit hash chain
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/audit/chain/verify", boot.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("audit chain verify failed (%d): %s", resp.StatusCode, string(raw))
	}
	var chainRep db.AuditChainVerifyReport
	_ = json.Unmarshal(raw, &chainRep)
	if !chainRep.Valid || chainRep.CheckedRows < 1 || chainRep.FirstSeq != 1 || chainRep.LastRowHash == "" {
		t.Fatalf("unexpected valid chain report: %+v", chainRep)
	}

	// 3. Configure SIEM webhook & test connectivity
	var siemMu sync.Mutex
	var siemHits int
	var siemAuth string
	siemWebhook := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		siemMu.Lock()
		siemHits++
		siemAuth = r.Header.Get("Authorization")
		siemMu.Unlock()
		w.WriteHeader(http.StatusOK)
	}))
	defer siemWebhook.Close()

	resp, raw = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/security/siem", boot.AccessToken, map[string]any{
		"enabled":        true,
		"webhookEnabled": true,
		"webhookUrl":     siemWebhook.URL,
		"webhookToken":   "tok-dphase1",
		"minRiskLevel":   "medium",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("save SIEM config failed (%d): %s", resp.StatusCode, string(raw))
	}
	if !strings.Contains(string(raw), `"webhookTokenSet":true`) || strings.Contains(string(raw), "tok-dphase1") {
		t.Fatalf("SIEM token should be masked on save response: %s", string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/security/siem/test", boot.AccessToken, map[string]any{})
	if resp.StatusCode != 200 {
		t.Fatalf("test SIEM forwarder failed (%d): %s", resp.StatusCode, string(raw))
	}
	siemMu.Lock()
	if siemHits < 1 || siemAuth != "Bearer tok-dphase1" {
		t.Fatalf("expected >=1 webhook hit with bearer token, got hits=%d auth=%q", siemHits, siemAuth)
	}
	siemMu.Unlock()

	// 4. Create project & prod SQL asset, then verify scheduled PII auto-discovery + batch-enable
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/projects", boot.AccessToken, map[string]any{
		"projCode": "secp", "projName": "Security Project",
	})
	var projOut struct {
		Project db.Project `json:"project"`
	}
	_ = json.Unmarshal(raw, &projOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"projectId": projOut.Project.ID,
		"assetKind": "database",
		"envTier":   "prod",
		"driverKey": "postgresql",
		"assetName": "prod-pg-sec",
		"host":      "127.0.0.1",
		"port":      5432,
		"dbName":    "appdb",
		"username":  "ro_user",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create prod asset failed (%d): %s", resp.StatusCode, string(raw))
	}
	var assetOut struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &assetOut)

	resp, raw = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/sensitive/schedule", boot.AccessToken, map[string]any{
		"enabled":         true,
		"intervalHours":   12,
		"assetIds":        []string{assetOut.Asset.ID},
		"sampleRows":      5,
		"maxSampleTables": 10,
		"autoEnableMask":  false,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("save PII schedule failed (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/sensitive/schedule/run-now", boot.AccessToken, map[string]any{})
	if resp.StatusCode != 200 {
		t.Fatalf("run PII schedule now failed (%d): %s", resp.StatusCode, string(raw))
	}
	var scanRunOut struct {
		Found   int `json:"found"`
		Created int `json:"created"`
	}
	_ = json.Unmarshal(raw, &scanRunOut)
	if scanRunOut.Found < 2 || scanRunOut.Created < 2 {
		t.Fatalf("expected >=2 discovered PII columns, got %+v", scanRunOut)
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/sensitive/columns?assetId="+assetOut.Asset.ID, boot.AccessToken, nil)
	var sensList struct {
		Items []db.SensitiveColumnTag `json:"items"`
	}
	_ = json.Unmarshal(raw, &sensList)
	if len(sensList.Items) < 2 || sensList.Items[0].Enabled {
		t.Fatalf("expected disabled discovered tags waiting confirmation, got %+v", sensList.Items)
	}
	var ids []string
	for _, it := range sensList.Items {
		ids = append(ids, it.ID)
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/sensitive/columns/batch-enable", boot.AccessToken, map[string]any{
		"ids":     ids,
		"enabled": true,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("batch-enable PII failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 5. Enable RequireMfaForSensitiveOps and verify Step-Up MFA flow on prod ticket approval
	resp, raw = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/security/policy", boot.AccessToken, map[string]any{
		"requireMfaForSensitiveOps": true,
		"mfaStepUpTtlMinutes":       15,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("save security policy failed (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets", boot.AccessToken, map[string]any{
		"ticketKind": "dml_change",
		"assetId":    assetOut.Asset.ID,
		"title":      "MFA gated prod update",
		"payload": map[string]any{
			"database": "appdb",
			"schema":   "public",
			"sql":      "UPDATE public.orders SET id = 1 WHERE id = 1;",
		},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create prod ticket failed (%d): %s", resp.StatusCode, string(raw))
	}
	var createdTkt struct {
		Ticket db.Ticket `json:"ticket"`
	}
	_ = json.Unmarshal(raw, &createdTkt)

	// Approve without MFA enrollment -> 403 mfa_enrollment_required
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+createdTkt.Ticket.ID+"/approve", boot.AccessToken, map[string]any{
		"decision": "approve",
	})
	if resp.StatusCode != 403 || !strings.Contains(string(raw), "mfa_enrollment_required") {
		t.Fatalf("expected 403 mfa_enrollment_required, got (%d): %s", resp.StatusCode, string(raw))
	}

	// Setup & enable user TOTP MFA
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/mfa/setup", boot.AccessToken, map[string]any{})
	var mfaSetup struct {
		Secret string `json:"secret"`
	}
	_ = json.Unmarshal(raw, &mfaSetup)
	totpCode, err := generateTOTPForStep(mfaSetup.Secret, time.Now().Unix()/30)
	if err != nil {
		t.Fatalf("generateTOTPForStep: %v", err)
	}
	resp, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/mfa/verify", boot.AccessToken, map[string]any{
		"code": totpCode,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("MFA verify failed: %d", resp.StatusCode)
	}

	// Approve before step-up -> 403 mfa_required
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+createdTkt.Ticket.ID+"/approve", boot.AccessToken, map[string]any{
		"decision": "approve",
	})
	if resp.StatusCode != 403 || !strings.Contains(string(raw), "mfa_required") {
		t.Fatalf("expected 403 mfa_required, got (%d): %s", resp.StatusCode, string(raw))
	}

	// Perform step-up MFA, then approve succeeds
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/mfa/step-up", boot.AccessToken, map[string]any{
		"code": totpCode,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("MFA step-up failed (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+createdTkt.Ticket.ID+"/approve", boot.AccessToken, map[string]any{
		"decision": "approve",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("prod ticket approve after MFA step-up failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 6. Check OpenAPI 3.0.3 JSON/YAML/Docs + enriched /metrics
	for _, tc := range []struct {
		path    string
		contain string
	}{
		{"/api/v1/openapi.json", `"openapi":"3.0.3"`},
		{"/api/v1/openapi.yaml", "openapi: \"3.0.3\""},
		{"/api/v1/docs", "Quesail OpenAPI 3.0.3"},
		{"/metrics", "quesail_audit_events_total"},
		{"/metrics", "quesail_http_responses_total"},
		{"/metrics", "quesail_siem_events_sent_total"},
	} {
		rGet, gErr := client.Get(ts.URL + tc.path)
		if gErr != nil {
			t.Fatalf("GET %s failed: %v", tc.path, gErr)
		}
		bodyBytes, _ := io.ReadAll(rGet.Body)
		_ = rGet.Body.Close()
		if rGet.StatusCode != 200 || !strings.Contains(string(bodyBytes), tc.contain) {
			t.Fatalf("GET %s unexpected status=%d or missing %q", tc.path, rGet.StatusCode, tc.contain)
		}
	}
}
