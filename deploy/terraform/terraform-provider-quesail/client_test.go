package main

import (
	"context"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func TestTerraformProviderClient(t *testing.T) {
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Header.Get("Authorization") != "Bearer tf-tok" {
			w.WriteHeader(http.StatusUnauthorized)
			return
		}
		switch r.URL.Path {
		case "/iac/terraform/export":
			_ = json.NewEncoder(w).Encode(map[string]any{
				"mainTf":      `resource "quesail_project" "default" {}`,
				"variablesTf": `variable "quesail_api_token" {}`,
			})
		case "/assets":
			var in AssetSpec
			_ = json.NewDecoder(r.Body).Decode(&in)
			in.ID = "ast-100"
			w.WriteHeader(http.StatusCreated)
			_ = json.NewEncoder(w).Encode(map[string]any{"asset": in})
		case "/env-policies":
			w.WriteHeader(http.StatusOK)
			_, _ = w.Write([]byte(`{"ok":true}`))
		}
	}))
	defer srv.Close()

	cli := NewClient(srv.URL, "tf-tok")
	mainTF, varsTF, err := cli.ExportHCL(context.Background())
	if err != nil || !strings.Contains(mainTF, "quesail_project") || !strings.Contains(varsTF, "quesail_api_token") {
		t.Fatalf("ExportHCL failed: err=%v main=%s", err, mainTF)
	}

	ast, err := cli.CreateAsset(context.Background(), AssetSpec{
		ProjectID: "proj-default",
		AssetName: "prod-pg",
		AssetKind: "database",
		DriverKey: "postgresql",
		EnvTier:   "prod",
		Host:      "10.0.0.12",
		Port:      5432,
	})
	if err != nil || ast.ID != "ast-100" {
		t.Fatalf("CreateAsset failed: err=%v ast=%+v", err, ast)
	}
	if err := cli.UpsertEnvPolicy(context.Background(), EnvPolicySpec{EnvTier: "prod", RequireTicket: true}); err != nil {
		t.Fatalf("UpsertEnvPolicy failed: %v", err)
	}
}
