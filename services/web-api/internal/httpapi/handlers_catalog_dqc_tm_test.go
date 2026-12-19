package httpapi

import (
	"encoding/json"
	"net/http"
	"strings"
	"testing"
)

func TestCatalogDQCTimeMachineEndpoints(t *testing.T) {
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

	rAsset, rawAsset := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", token, map[string]any{
		"assetName": "BizPG", "assetKind": "database", "driverKey": "postgresql",
		"envTier": "prod", "host": "127.0.0.1", "port": 6399, "dbName": "biz", "authMode": "passwordless",
	})
	if rAsset.StatusCode != http.StatusCreated && rAsset.StatusCode != http.StatusOK {
		t.Fatalf("create asset failed: %d %s", rAsset.StatusCode, string(rawAsset))
	}
	var assetOut struct {
		Asset struct{ ID string `json:"id"` } `json:"asset"`
	}
	_ = json.Unmarshal(rawAsset, &assetOut)
	aid := assetOut.Asset.ID

	// 1. Data Catalog Wiki CRUD + semantic search
	rW, rawW := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/catalog/wiki", token, map[string]any{
		"assetId": aid, "assetName": "BizPG", "schema": "public", "tableName": "orders", "columnName": "paid_cents",
		"businessName": "实付金额（分）", "description": "扣除优惠券后的真实支付金额", "owner": "张三", "sensitivity": "P3",
		"tags": []string{"财务", "核心指标"},
	})
	if rW.StatusCode != http.StatusOK {
		t.Fatalf("save wiki failed: %d %s", rW.StatusCode, string(rawW))
	}
	rSearch, rawSearch := doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/catalog/wiki/search?q=实付金额", token, nil)
	if rSearch.StatusCode != http.StatusOK || !strings.Contains(string(rawSearch), "paid_cents") {
		t.Fatalf("semantic wiki search failed: %d %s", rSearch.StatusCode, string(rawSearch))
	}

	// 2. DQC rule CRUD + run (gracefully records error when dummy DB unreachable)
	rRule, rawRule := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/dqc/rules", token, map[string]any{
		"name": "订单金额非空率", "enabled": true, "assetId": aid, "schema": "public", "tableName": "orders",
		"columnName": "paid_cents", "ruleType": "not_null", "threshold": 0.5, "severity": "error",
	})
	if rRule.StatusCode != http.StatusOK {
		t.Fatalf("save dqc rule failed: %d %s", rRule.StatusCode, string(rawRule))
	}
	var ruleOut struct {
		Item DQCRule `json:"item"`
	}
	_ = json.Unmarshal(rawRule, &ruleOut)
	if rRun, rawRun := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/dqc/rules/"+ruleOut.Item.ID+"/run", token, nil); rRun.StatusCode != http.StatusOK || !strings.Contains(string(rawRun), "null_cnt") {
		t.Fatalf("run dqc rule failed: %d %s", rRun.StatusCode, string(rawRun))
	}

	// 3. Schema Time Machine capture two snapshots + diff + rollback SQL
	rS1, rawS1 := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/schema-history/capture", token, map[string]any{
		"assetId": aid, "tableName": "orders", "source": "manual",
		"ddlSql": "CREATE TABLE orders (\n  id BIGINT PRIMARY KEY,\n  legacy_code VARCHAR(32)\n);",
	})
	rS2, rawS2 := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/schema-history/capture", token, map[string]any{
		"assetId": aid, "tableName": "orders", "source": "ticket", "ticketNo": "TK-101",
		"ddlSql": "CREATE TABLE orders (\n  id BIGINT PRIMARY KEY,\n  paid_cents BIGINT NOT NULL\n);",
	})
	var s1Out, s2Out struct {
		Item SchemaSnapshot `json:"item"`
	}
	_ = json.Unmarshal(rawS1, &s1Out)
	_ = json.Unmarshal(rawS2, &s2Out)
	if rS1.StatusCode != http.StatusOK || rS2.StatusCode != http.StatusOK {
		t.Fatalf("capture snapshots failed: %d/%d", rS1.StatusCode, rS2.StatusCode)
	}
	rDiff, rawDiff := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/schema-history/diff", token, map[string]any{
		"fromSnapshotId": s1Out.Item.ID,
		"toSnapshotId":   s2Out.Item.ID,
	})
	if rDiff.StatusCode != http.StatusOK || !strings.Contains(string(rawDiff), "DROP COLUMN paid_cents") || !strings.Contains(string(rawDiff), "ADD COLUMN legacy_code") {
		t.Fatalf("schema diff failed: %d %s", rDiff.StatusCode, string(rawDiff))
	}
}
