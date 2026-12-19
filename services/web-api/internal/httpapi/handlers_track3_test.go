package httpapi

import (
	"encoding/json"
	"net/http"
	"testing"
)

func TestParseRedisSlowlogEntries(t *testing.T) {
	raw := []any{
		[]any{
			int64(42),
			int64(1730000100),
			int64(12345),
			[]any{"KEYS", "*"},
			"127.0.0.1:54321",
			"cli",
		},
		[]any{
			int64(43),
			int64(1730000105),
			int64(500),
			[]any{"GET", "user:1"},
		},
		"malformed",
	}
	items := parseRedisSlowlogEntries(raw)
	if len(items) != 2 {
		t.Fatalf("expected 2 entries, got %d", len(items))
	}
	if items[0].ID != 42 || items[0].DurationUs != 12345 || items[0].Command != "KEYS *" || items[0].ClientAddr != "127.0.0.1:54321" || items[0].ClientName != "cli" {
		t.Fatalf("unexpected first entry: %+v", items[0])
	}
	if items[1].ID != 43 || items[1].Command != "GET user:1" {
		t.Fatalf("unexpected second entry: %+v", items[1])
	}
}

func TestRedisSlowlogAndPubSubUnreachableReturns502(t *testing.T) {
	ts, _, _ := setupTestServer(t)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Super Admin", "password": "AdminPass123!",
	})
	if resp.StatusCode != http.StatusCreated {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)
	token := boot.AccessToken

	rAsset, rawAsset := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", token, map[string]any{
		"assetName": "DummyRedis",
		"assetKind": "cache",
		"driverKey": "redis",
		"envTier":   "dev",
		"host":      "127.0.0.1",
		"port":      6399,
		"authMode":  "passwordless",
	})
	if rAsset.StatusCode != http.StatusCreated && rAsset.StatusCode != http.StatusOK {
		t.Fatalf("create redis asset: got %d (%s)", rAsset.StatusCode, string(rawAsset))
	}
	var assetResp struct {
		Asset struct {
			ID string `json:"id"`
		} `json:"asset"`
	}
	_ = json.Unmarshal(rawAsset, &assetResp)
	assetID := assetResp.Asset.ID
	if assetID == "" {
		t.Fatalf("empty redis asset id: %s", string(rawAsset))
	}

	if r, body := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/multimodal/"+assetID+"/redis/slowlog", token, map[string]any{"count": 10}); r.StatusCode != http.StatusBadGateway {
		t.Fatalf("expected 502 for unreachable redis slowlog, got %d (%s)", r.StatusCode, string(body))
	}
	if r, body := doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/multimodal/"+assetID+"/redis/pubsub?pattern=orders:*&durationSec=5", token, nil); r.StatusCode != http.StatusBadGateway {
		t.Fatalf("expected 502 for unreachable redis pubsub, got %d (%s)", r.StatusCode, string(body))
	}
}
