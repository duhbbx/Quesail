package httpapi

import (
	"encoding/json"
	"net/http"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/db"
)

func TestUserConnectionLayoutCRUDAndIsolation(t *testing.T) {
	ts, _, _ := setupTestServerWithMock(t, nil)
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

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/roles", boot.AccessToken, map[string]any{
		"roleCode": "dev_layout_test",
		"roleName": "Dev Layout Test",
		"perms": map[string]any{
			"menus":        []string{"workbench"},
			"capabilities": []string{"query:read"},
		},
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create role failed (%d): %s", resp.StatusCode, string(raw))
	}
	var roleOut struct {
		Role db.Role `json:"role"`
	}
	_ = json.Unmarshal(raw, &roleOut)

	createUser := func(username string) string {
		r, b := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
			"username": username, "displayName": username, "email": username + "@quesail.io",
			"password": "DevStrong!2026", "mustResetPw": false, "roleIds": []string{roleOut.Role.ID},
		})
		if r.StatusCode != 201 {
			t.Fatalf("create user %s failed (%d): %s", username, r.StatusCode, string(b))
		}
		lr, lb := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
			"mode": "local", "username": username, "password": "DevStrong!2026",
		})
		if lr.StatusCode != 200 {
			t.Fatalf("login %s failed (%d): %s", username, lr.StatusCode, string(lb))
		}
		var tok struct {
			AccessToken string `json:"accessToken"`
		}
		_ = json.Unmarshal(lb, &tok)
		return tok.AccessToken
	}

	user1Token := createUser("layout_u1")
	user2Token := createUser("layout_u2")

	// 1. Initial GET returns empty default custom layout.
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/me/connection-layout", user1Token, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("get default layout failed (%d): %s", resp.StatusCode, string(raw))
	}
	var getOut struct {
		Layout UserConnectionLayout `json:"layout"`
	}
	if err := json.Unmarshal(raw, &getOut); err != nil {
		t.Fatalf("decode default layout: %v", err)
	}
	if getOut.Layout.SortMode != "custom" || len(getOut.Layout.Groups) != 0 {
		t.Fatalf("unexpected default layout: %+v", getOut.Layout)
	}

	// 2. PUT saves custom groups, ordering, pinning, and sort mode for user1.
	payload := map[string]any{
		"layout": map[string]any{
			"groups": []map[string]any{
				{"id": "ug-core", "name": "核心生产关注"},
				{"id": "__default__", "name": "illegal"},
			},
			"groupOrder":      []string{"ug-core", "__default__", "ug-core"},
			"assetGroupMap":   map[string]string{"asset-1": "ug-core", "": "drop"},
			"groupAssetOrder": map[string][]string{"ug-core": {"asset-1", "asset-2", "asset-1"}},
			"sortMode":        "env",
			"pinnedAssetIds":  []string{"asset-1"},
		},
	}
	resp, raw = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/me/connection-layout", user1Token, payload)
	if resp.StatusCode != 200 {
		t.Fatalf("save layout failed (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/me/connection-layout", user1Token, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("get saved layout failed (%d): %s", resp.StatusCode, string(raw))
	}
	_ = json.Unmarshal(raw, &getOut)
	if getOut.Layout.SortMode != "env" ||
		len(getOut.Layout.Groups) != 1 ||
		getOut.Layout.Groups[0].ID != "ug-core" ||
		getOut.Layout.AssetGroupMap["asset-1"] != "ug-core" ||
		len(getOut.Layout.GroupAssetOrder["ug-core"]) != 2 ||
		len(getOut.Layout.PinnedAssetIDs) != 1 {
		t.Fatalf("unexpected saved layout: %+v", getOut.Layout)
	}

	// 3. User2 remains isolated and still sees default layout.
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/me/connection-layout", user2Token, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("user2 get layout failed (%d): %s", resp.StatusCode, string(raw))
	}
	var user2Out struct {
		Layout UserConnectionLayout `json:"layout"`
	}
	_ = json.Unmarshal(raw, &user2Out)
	if len(user2Out.Layout.Groups) != 0 || user2Out.Layout.SortMode != "custom" || len(user2Out.Layout.PinnedAssetIDs) != 0 {
		t.Fatalf("user2 layout should stay isolated/default, got: %+v", user2Out.Layout)
	}

	// 4. DELETE resets user1 back to default layout.
	resp, raw = doJSON(t, client, http.MethodDelete, ts.URL+"/api/v1/me/connection-layout", user1Token, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("reset layout failed (%d): %s", resp.StatusCode, string(raw))
	}
	var resetOut struct {
		Layout UserConnectionLayout `json:"layout"`
	}
	if err := json.Unmarshal(raw, &resetOut); err != nil {
		t.Fatalf("decode reset layout: %v", err)
	}
	if len(resetOut.Layout.Groups) != 0 || resetOut.Layout.SortMode != "custom" || len(resetOut.Layout.AssetGroupMap) != 0 || len(resetOut.Layout.GroupAssetOrder) != 0 {
		t.Fatalf("expected reset layout to be empty custom, got: %+v", resetOut.Layout)
	}
}
