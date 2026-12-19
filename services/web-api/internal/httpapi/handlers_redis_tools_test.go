package httpapi

import (
	"encoding/json"
	"net/http"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestRedisToolsSafetyGuards(t *testing.T) {
	ts, _, _ := setupTestServerWithMock(t, &worker.MockClient{})
	token, _, _ := bootstrapAndCreateTwoAssets(t, ts, false, "dev")
	client := ts.Client()

	createRedis := func(name, env string) string {
		resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", token, map[string]any{
			"name": name, "assetKind": "database", "driverKey": "redis", "envTier": env,
			"host": "127.0.0.1", "port": 6399, "passwordMode": "passwordless",
		})
		if resp.StatusCode != http.StatusCreated {
			t.Fatalf("create redis (%s) failed (%d): %s", env, resp.StatusCode, string(raw))
		}
		var out struct {
			Asset struct {
				ID string `json:"id"`
			} `json:"asset"`
		}
		_ = json.Unmarshal(raw, &out)
		return out.Asset.ID
	}

	devID := createRedis("Redis Dev", "dev")
	prodID := createRedis("Redis Prod", "prod")

	// 1. Bare "*" rejected with 400
	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/multimodal/"+devID+"/redis/prefix-delete", token, map[string]any{
		"db": 0, "prefix": "*", "dryRun": true,
	})
	if resp.StatusCode != http.StatusBadRequest {
		t.Fatalf("expected 400 for bare *, got %d: %s", resp.StatusCode, string(raw))
	}

	// 2. Prod delete without dryRun blocked with 403
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/multimodal/"+prodID+"/redis/prefix-delete", token, map[string]any{
		"db": 0, "prefix": "cache:", "confirm": true, "dryRun": false,
	})
	if resp.StatusCode != http.StatusForbidden {
		t.Fatalf("expected 403 for prod prefix delete, got %d: %s", resp.StatusCode, string(raw))
	}

	// 3. Unconfirmed dev delete blocked with 400
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/multimodal/"+devID+"/redis/prefix-delete", token, map[string]any{
		"db": 0, "prefix": "cache:", "confirm": false, "dryRun": false,
	})
	if resp.StatusCode != http.StatusBadRequest {
		t.Fatalf("expected 400 for unconfirmed delete, got %d: %s", resp.StatusCode, string(raw))
	}
}
