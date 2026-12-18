package kms

import (
	"context"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"sync"
	"testing"
)

func TestVaultClientHealthWriteRead(t *testing.T) {
	var mu sync.Mutex
	store := map[string]map[string]any{}

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/v1/sys/health" {
			w.WriteHeader(http.StatusOK)
			_, _ = w.Write([]byte(`{"initialized":true,"sealed":false}`))
			return
		}
		if r.Header.Get("X-Vault-Token") != "hvs.test-token" {
			w.WriteHeader(http.StatusForbidden)
			return
		}
		if r.Method == http.MethodPost {
			var body struct {
				Data map[string]any `json:"data"`
			}
			_ = json.NewDecoder(r.Body).Decode(&body)
			mu.Lock()
			store[r.URL.Path] = body.Data
			mu.Unlock()
			w.WriteHeader(http.StatusOK)
			_, _ = w.Write([]byte(`{"data":{"version":1}}`))
			return
		}
		if r.Method == http.MethodGet {
			mu.Lock()
			d, ok := store[r.URL.Path]
			mu.Unlock()
			if !ok {
				w.WriteHeader(http.StatusNotFound)
				return
			}
			_ = json.NewEncoder(w).Encode(map[string]any{"data": map[string]any{"data": d}})
		}
	}))
	defer srv.Close()

	cli := NewVaultClient(VaultConfig{
		Enabled:    true,
		Addr:       srv.URL,
		MountPath:  "secret",
		PathPrefix: "quesail/assets",
		Token:      "hvs.test-token",
	})
	if err := cli.Health(context.Background()); err != nil {
		t.Fatalf("Health failed: %v", err)
	}
	if err := cli.WriteAssetSecret(context.Background(), "asset-1", map[string]any{
		"username": "postgres",
		"password": "vault-rotated-password",
	}); err != nil {
		t.Fatalf("WriteAssetSecret failed: %v", err)
	}
	got, err := cli.ReadAssetSecret(context.Background(), "asset-1")
	if err != nil {
		t.Fatalf("ReadAssetSecret failed: %v", err)
	}
	if got["password"] != "vault-rotated-password" || got["username"] != "postgres" {
		t.Fatalf("unexpected Vault data: %+v", got)
	}
}
