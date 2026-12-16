package main

import (
	"bytes"
	"context"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/config"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/httpapi"
)

func TestRunImportQuesailCLIFileAndStdin(t *testing.T) {
	ctx := context.Background()
	tmp := t.TempDir()
	dbPath := filepath.Join(tmp, "cli.db")

	cfg, err := config.ParseFlags([]string{"-db-driver", "sqlite", "-db-dsn", dbPath, "-import-quesail", "-"})
	if err != nil {
		t.Fatalf("ParseFlags: %v", err)
	}
	if cfg.ImportQuesail != "-" {
		t.Fatalf("expected ImportQuesail='-', got %q", cfg.ImportQuesail)
	}

	st, err := db.Open(ctx, cfg.DBDriver, cfg.DBDSN)
	if err != nil {
		t.Fatalf("db.Open: %v", err)
	}
	defer st.Close()

	// 1. Stdin import without any ungrouped connection -> no default project created.
	stdinPayload := `{
		"groups": [{"id": "team-a", "name": "研发一组"}],
		"connections": [{
			"id": "conn-1",
			"name": "mysql-dev",
			"driver": "mysql",
			"host": "127.0.0.1",
			"port": 3306,
			"database": "app",
			"user": "root",
			"groupId": "team-a",
			"environment": "dev"
		}],
		"rewriteLocalhostToDockerHost": false
	}`
	var stdout bytes.Buffer
	if err := runImportQuesail(ctx, st, "-", strings.NewReader(stdinPayload), &stdout); err != nil {
		t.Fatalf("runImportQuesail stdin: %v", err)
	}
	var res1 httpapi.QuesailImportResult
	if err := json.Unmarshal(stdout.Bytes(), &res1); err != nil {
		t.Fatalf("unmarshal stdout: %v (%s)", err, stdout.String())
	}
	if res1.ImportedProjects != 1 || res1.ImportedAssets != 1 || res1.SkippedAssets != 0 {
		t.Fatalf("unexpected stdin result: %+v", res1)
	}
	projs, _ := st.ListProjects(ctx, "", 0)
	for _, p := range projs {
		if p.ProjCode == "default" {
			t.Fatalf("did not expect fallback default project when all connections matched a group")
		}
	}
	assets, _ := st.ListAssets(ctx, nil, "")
	if len(assets) != 1 || assets[0].Host != "127.0.0.1" {
		t.Fatalf("expected 127.0.0.1 preserved when rewriteLocalhostToDockerHost=false, got %+v", assets)
	}

	// 2. File import with duplicate + new connection.
	jsonFile := filepath.Join(tmp, "export.json")
	filePayload := `{
		"groups": [{"id": "team-a", "name": "研发一组"}],
		"connections": [
			{"id": "conn-1", "name": "mysql-dev", "driver": "mysql", "host": "127.0.0.1", "port": 3306, "groupId": "team-a"},
			{"id": "conn-2", "name": "redis-local", "driver": "redis", "host": "localhost", "port": 6379, "groupId": "team-a"}
		],
		"rewriteLocalhostToDockerHost": true
	}`
	if err := os.WriteFile(jsonFile, []byte(filePayload), 0o600); err != nil {
		t.Fatalf("WriteFile: %v", err)
	}
	stdout.Reset()
	if err := runImportQuesail(ctx, st, jsonFile, nil, &stdout); err != nil {
		t.Fatalf("runImportQuesail file: %v", err)
	}
	var res2 httpapi.QuesailImportResult
	if err := json.Unmarshal(stdout.Bytes(), &res2); err != nil {
		t.Fatalf("unmarshal stdout2: %v", err)
	}
	if res2.ImportedProjects != 0 || res2.ImportedAssets != 1 || res2.SkippedAssets != 1 || res2.TotalInput != 2 {
		t.Fatalf("unexpected file result: %+v", res2)
	}
}
