package httpapi

import (
	"encoding/json"
	"net/http"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/db"
)

func TestUserPreferencesCRUDAndIsolation(t *testing.T) {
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
		"roleCode": "dev_prefs_test",
		"roleName": "Dev Prefs Test",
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

	u1Token := createUser("prefs_u1")
	u2Token := createUser("prefs_u2")

	// 1. Default GET returns empty override object.
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/me/preferences", u1Token, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("get default user prefs failed (%d): %s", resp.StatusCode, string(raw))
	}
	var out struct {
		Preferences UserWorkbenchPreferences `json:"preferences"`
	}
	if err := json.Unmarshal(raw, &out); err != nil {
		t.Fatalf("decode default user prefs: %v", err)
	}
	if out.Preferences.ObjectNavigation != nil || out.Preferences.QueryResult != nil {
		t.Fatalf("expected empty user overrides, got %+v", out.Preferences)
	}

	// 2. PUT saves user1 navigation & grid overrides.
	resp, raw = doJSON(t, client, http.MethodPut, ts.URL+"/api/v1/me/preferences", u1Token, map[string]any{
		"preferences": map[string]any{
			"objectNavigation": map[string]any{
				"showCounts":          false,
				"prefetchCounts":      true,
				"showComments":        true,
				"hiddenTablePrefixes": "tmp_, bak_",
			},
			"queryResult": map[string]any{
				"showGridColumnComments": false,
			},
		},
	})
	if resp.StatusCode != 200 {
		t.Fatalf("save user prefs failed (%d): %s", resp.StatusCode, string(raw))
	}

	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/me/preferences", u1Token, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("get saved user prefs failed (%d): %s", resp.StatusCode, string(raw))
	}
	out = struct {
		Preferences UserWorkbenchPreferences `json:"preferences"`
	}{}
	if err := json.Unmarshal(raw, &out); err != nil {
		t.Fatalf("decode saved user prefs: %v", err)
	}
	if out.Preferences.ObjectNavigation == nil ||
		out.Preferences.ObjectNavigation.ShowCounts == nil ||
		*out.Preferences.ObjectNavigation.ShowCounts != false ||
		out.Preferences.ObjectNavigation.ShowComments == nil ||
		*out.Preferences.ObjectNavigation.ShowComments != true ||
		out.Preferences.ObjectNavigation.HiddenTablePrefixes == nil ||
		*out.Preferences.ObjectNavigation.HiddenTablePrefixes != "tmp_, bak_" {
		t.Fatalf("unexpected saved objectNavigation prefs: %+v", out.Preferences.ObjectNavigation)
	}
	if out.Preferences.QueryResult == nil ||
		out.Preferences.QueryResult.ShowGridColumnComments == nil ||
		*out.Preferences.QueryResult.ShowGridColumnComments != false {
		t.Fatalf("unexpected saved queryResult prefs: %+v", out.Preferences.QueryResult)
	}

	// 3. User2 remains isolated with no overrides.
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/me/preferences", u2Token, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("u2 get user prefs failed (%d): %s", resp.StatusCode, string(raw))
	}
	var u2Out struct {
		Preferences UserWorkbenchPreferences `json:"preferences"`
	}
	_ = json.Unmarshal(raw, &u2Out)
	if u2Out.Preferences.ObjectNavigation != nil || u2Out.Preferences.QueryResult != nil {
		t.Fatalf("expected isolated empty overrides for u2, got %+v", u2Out.Preferences)
	}

	// 4. DELETE resets user1 back to empty overrides.
	resp, raw = doJSON(t, client, http.MethodDelete, ts.URL+"/api/v1/me/preferences", u1Token, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("reset user prefs failed (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodGet, ts.URL+"/api/v1/me/preferences", u1Token, nil)
	if resp.StatusCode != 200 {
		t.Fatalf("get reset user prefs failed (%d): %s", resp.StatusCode, string(raw))
	}
	var resetOut struct {
		Preferences UserWorkbenchPreferences `json:"preferences"`
	}
	_ = json.Unmarshal(raw, &resetOut)
	if resetOut.Preferences.ObjectNavigation != nil || resetOut.Preferences.QueryResult != nil {
		t.Fatalf("expected empty overrides after reset, got %+v", resetOut.Preferences)
	}
}
