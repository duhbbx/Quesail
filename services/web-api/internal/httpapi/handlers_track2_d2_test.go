package httpapi

import (
	"bytes"
	"context"
	"crypto/hmac"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"io"
	"net/http"
	"strings"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/crypto"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestTrack2GitOpsPamAndHAStatus(t *testing.T) {
	mockW := &worker.MockClient{
		PolicyCheckFn: func(_ context.Context, p worker.PolicyCheckParams) (worker.PolicyCheckResult, error) {
			return worker.PolicyCheckResult{Allowed: true, EffectiveAction: "allow", Summary: "GitOps SQL 规则校验通过"}, nil
		},
		QueryFn: func(_ context.Context, p worker.QueryParams) (worker.QueryResult, error) {
			return worker.QueryResult{Columns: []string{"1"}, Rows: [][]any{{1}}, AffectedRows: 1}, nil
		},
	}

	ts, srv, st := setupSuiteServer(t, mockW)
	client := ts.Client()

	// 1. Bootstrap admin + publish workflow for GitOps auto-ticket
	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "d2_admin", "displayName": "D2 Admin", "email": "d2@quesail.io", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workflows", boot.AccessToken, map[string]any{
		"tplName":   "GitOps Auto Flow",
		"isEnabled": true,
		"match":     map[string]any{"envTiers": []string{"prod", "dev"}},
		"graph": map[string]any{
			"nodes": []map[string]any{
				{"id": "n1", "type": "start", "data": map[string]any{"label": "提交"}},
				{"id": "n2", "type": "approval", "data": map[string]any{"label": "DBA", "approverRoles": []string{"super_admin"}}},
				{"id": "n3", "type": "end", "data": map[string]any{"label": "完成"}},
			},
			"edges": []map[string]any{
				{"id": "e1", "source": "n1", "target": "n2"},
				{"id": "e2", "source": "n2", "target": "n3"},
			},
		},
	})
	var wf struct {
		Template db.WorkflowTemplate `json:"template"`
	}
	_ = json.Unmarshal(raw, &wf)
	_, _ = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workflows/"+wf.Template.ID+"/publish", boot.AccessToken, nil)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
		"projectId": "proj-default", "assetName": "d2-pg-prod", "assetKind": "database", "driverKey": "postgresql",
		"envTier": "prod", "host": "127.0.0.1", "port": 5432, "dbName": "appdb", "username": "pam_svc", "password": "InitialSecretPassword!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create asset failed (%d): %s", resp.StatusCode, string(raw))
	}
	var assetWrap struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &assetWrap)
	asset := assetWrap.Asset

	// 2. GitOps Repo CRUD & Secret Masking
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/gitops/repos", boot.AccessToken, map[string]any{
		"repoName":         "acme/db-migrations",
		"provider":         "github",
		"repoUrl":          "https://github.com/acme/db-migrations",
		"targetBranch":     "main",
		"sqlPathGlob":      "*.sql",
		"assetId":          asset.ID,
		"databaseName":     "appdb",
		"schemaName":       "public",
		"webhookSecret":    "super-hmac-secret",
		"autoCreateTicket": true,
		"enabled":          true,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("save gitops repo failed (%d): %s", resp.StatusCode, string(raw))
	}
	if strings.Contains(string(raw), "super-hmac-secret") {
		t.Fatalf("webhookSecret must never be returned in API response: %s", string(raw))
	}
	var repoWrap struct {
		Item db.GitOpsRepo `json:"item"`
	}
	_ = json.Unmarshal(raw, &repoWrap)
	if !repoWrap.Item.WebhookSecretSet {
		t.Fatalf("expected webhookSecretSet=true, got %+v", repoWrap.Item)
	}

	// Simulate PR check
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/gitops/repos/"+repoWrap.Item.ID+"/simulate", boot.AccessToken, map[string]any{
		"eventType": "pull_request",
		"branch":    "feat/add-idx",
		"prNumber":  "#42",
		"files":     []map[string]any{{"path": "migrations/042.sql", "sql": "CREATE INDEX idx_orders_uid ON orders(user_id);"}},
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"policyStatus":"passed"`) {
		t.Fatalf("simulate gitops failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Signed GitHub Webhook (invalid signature rejected; valid signature on merge auto-creates ticket)
	webhookBody := []byte(`{"eventType":"merge","branch":"main","commitSha":"abcdef123456","prNumber":"#43","actorName":"d2_admin","files":[{"path":"migrations/043.sql","sql":"ALTER TABLE public.orders ADD COLUMN note VARCHAR(120);"}]}`)
	badReq, _ := http.NewRequest(http.MethodPost, ts.URL+"/api/v1/callbacks/gitops/"+repoWrap.Item.ID, bytes.NewReader(webhookBody))
	badReq.Header.Set("Content-Type", "application/json")
	badReq.Header.Set("X-Hub-Signature-256", "sha256=deadbeef")
	badResp, _ := client.Do(badReq)
	_ = badResp.Body.Close()
	if badResp.StatusCode != 401 {
		t.Fatalf("expected 401 on invalid webhook signature, got %d", badResp.StatusCode)
	}

	mac := hmac.New(sha256.New, []byte("super-hmac-secret"))
	mac.Write(webhookBody)
	goodSig := "sha256=" + hex.EncodeToString(mac.Sum(nil))
	goodReq, _ := http.NewRequest(http.MethodPost, ts.URL+"/api/v1/callbacks/gitops/"+repoWrap.Item.ID, bytes.NewReader(webhookBody))
	goodReq.Header.Set("Content-Type", "application/json")
	goodReq.Header.Set("X-Hub-Signature-256", goodSig)
	goodResp, err := client.Do(goodReq)
	if err != nil {
		t.Fatalf("webhook request failed: %v", err)
	}
	goodRaw, _ := io.ReadAll(goodResp.Body)
	_ = goodResp.Body.Close()
	if goodResp.StatusCode != 200 || !strings.Contains(string(goodRaw), `"ticketNo":"TKT-`) {
		t.Fatalf("expected webhook merge to auto-create ticket (%d): %s", goodResp.StatusCode, string(goodRaw))
	}

	// 3. PAM Policy CRUD + Rotate Now (must rotate encrypted SecretBlob and NEVER leak plaintext password)
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/pam/policies", boot.AccessToken, map[string]any{
		"assetId":        asset.ID,
		"accountName":    "pam_svc",
		"rotationDays":   15,
		"passwordLength": 24,
		"kickSessions":   true,
		"enabled":        true,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("create pam policy failed (%d): %s", resp.StatusCode, string(raw))
	}
	var pamWrap struct {
		Item db.PamRotationPolicy `json:"item"`
	}
	_ = json.Unmarshal(raw, &pamWrap)

	beforeAsset, _ := st.GetAssetByID(context.Background(), asset.ID)
	var beforeSec crypto.SecretBlob
	_ = srv.vault.DecryptJSON(beforeAsset.SecretBlob, &beforeSec)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/pam/policies/"+pamWrap.Item.ID+"/rotate-now", boot.AccessToken, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("rotate pam now failed (%d): %s", resp.StatusCode, string(raw))
	}

	afterAsset, _ := st.GetAssetByID(context.Background(), asset.ID)
	var afterSec crypto.SecretBlob
	if err := srv.vault.DecryptJSON(afterAsset.SecretBlob, &afterSec); err != nil {
		t.Fatalf("decrypt rotated secret failed: %v", err)
	}
	if afterSec.Password == "" || afterSec.Password == beforeSec.Password || len(afterSec.Password) != 24 {
		t.Fatalf("expected 24-char rotated password different from original, got len=%d", len(afterSec.Password))
	}
	if strings.Contains(string(raw), afterSec.Password) {
		t.Fatalf("plaintext rotated password must NEVER appear in API response!")
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/pam/logs?policyId="+pamWrap.Item.ID, boot.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"verified":true`) || strings.Contains(string(raw), afterSec.Password) {
		t.Fatalf("pam logs check failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 4. HA status reports storageBackend & redisBus
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/system/ha-status", boot.AccessToken, nil)
	if resp.StatusCode != 200 || !strings.Contains(string(raw), `"storageBackend":"local"`) || !strings.Contains(string(raw), `"redisBus"`) {
		t.Fatalf("ha-status check failed (%d): %s", resp.StatusCode, string(raw))
	}
}
