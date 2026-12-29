package httpapi

import (
	"context"
	"encoding/json"
	"net/http"
	"strings"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

type webSyncMockWorker struct {
	*worker.MockClient
	lastRenameConfirmed bool
	lastPwdChanged      bool
}

func (m *webSyncMockWorker) ExportDictionary(_ context.Context, p worker.ExportDictionaryParams) (worker.ExportDictionaryResult, error) {
	return worker.ExportDictionaryResult{HTML: "<html><body>" + p.Schema + "</body></html>", Scope: p.Schema, TableCount: 2}, nil
}

func (m *webSyncMockWorker) FullTextSearch(_ context.Context, p worker.FullTextSearchParams) (worker.FullTextSearchResult, error) {
	return worker.FullTextSearchResult{
		Matches:       []worker.FullTextMatch{{Schema: p.Schema, Table: "orders", Column: "note", Value: p.Query, PreviewSQL: "SELECT * FROM orders"}},
		TablesScanned: 3,
		TablesMatched: 1,
	}, nil
}

func (m *webSyncMockWorker) RenameNamespacePlan(_ context.Context, p worker.RenameNamespaceParams) (worker.RenameNamespacePlanResult, error) {
	return worker.RenameNamespacePlanResult{Strategy: "native_ddl", CanProceed: true, PreviewSQLs: []string{"ALTER SCHEMA " + p.OldName + " RENAME TO " + p.NewName}}, nil
}

func (m *webSyncMockWorker) RenameNamespaceExecute(_ context.Context, p worker.RenameNamespaceParams) (worker.RenameNamespaceExecuteResult, error) {
	m.lastRenameConfirmed = p.Confirmed
	return worker.RenameNamespaceExecuteResult{Succeeded: true, StrategyUsed: "native_ddl", Summary: "renamed"}, nil
}

func (m *webSyncMockWorker) ColumnImpact(_ context.Context, p worker.ColumnImpactParams) (worker.ColumnImpactResult, error) {
	return worker.ColumnImpactResult{Schema: p.Schema, Table: p.Table, Column: p.Column, DirectCount: 1, Summary: "1 reference"}, nil
}

func (m *webSyncMockWorker) ChangeExpiredPassword(_ context.Context, _ worker.ChangeExpiredPasswordParams) (worker.ChangeExpiredPasswordResult, error) {
	m.lastPwdChanged = true
	return worker.ChangeExpiredPasswordResult{Supported: true, Succeeded: true}, nil
}

func (m *webSyncMockWorker) BatchObjectSQL(_ context.Context, p worker.BatchObjectSQLParams) (worker.BatchObjectSQLResult, error) {
	sql := strings.ToUpper(p.Action) + " TABLE " + strings.Join(p.Names, ", ") + ";"
	return worker.BatchObjectSQLResult{CombinedSQL: sql, Statements: []string{sql}, Count: len(p.Names)}, nil
}

func (m *webSyncMockWorker) ProfileResult(_ context.Context, p worker.ProfileResultParams) (worker.ProfileResultResponse, error) {
	return worker.ProfileResultResponse{TotalRows: int64(len(p.Rows)), ColumnCount: len(p.Columns), AvgFillRatePercent: 100}, nil
}

func (m *webSyncMockWorker) ConvertProcedural(_ context.Context, p worker.ConvertProceduralParams) (worker.ConvertProceduralResult, error) {
	return worker.ConvertProceduralResult{OK: true, ConvertedSQL: "-- converted to " + p.TargetDialect + "\n" + p.SQL}, nil
}

func (m *webSyncMockWorker) ScanPII(_ context.Context, p worker.ScanPIIParams) (worker.ScanPIIResult, error) {
	return worker.ScanPIIResult{
		Database:      p.Profile.Database,
		TablesScanned: 2,
		HighCount:     1,
		Findings:      []worker.PIIFinding{{Schema: p.Schema, Table: "users", Column: "phone", FindingKind: "china_mobile_phone", FindingLabel: "手机号", RiskLevel: "high", MaskedSamples: []string{"138****1234"}}},
		Markdown:      "# PII Report",
	}, nil
}

func (m *webSyncMockWorker) ObjectStorageOp(_ context.Context, p worker.ObjectStorageOpParams) (worker.ObjectStorageOpResult, error) {
	if p.Action == "preview_object" {
		return worker.ObjectStorageOpResult{Bucket: p.Bucket, Key: p.Key, Preview: `{"ok":true}`, DuckDBSQL: "SELECT * FROM 's3://" + p.Bucket + "/" + p.Key + "' LIMIT 100;", Status: 200}, nil
	}
	return worker.ObjectStorageOpResult{Buckets: []map[string]any{{"name": "logs"}}, Status: 200}, nil
}

func (m *webSyncMockWorker) VectorOp(_ context.Context, _ worker.VectorOpParams) (worker.VectorOpResult, error) {
	return worker.VectorOpResult{Status: 200, Columns: []string{"id", "score"}, Rows: [][]any{{"doc1", 0.98}}, RowCount: 1}, nil
}

func TestWebSyncEndpoints(t *testing.T) {
	baseMock := &worker.MockClient{}
	mock := &webSyncMockWorker{MockClient: baseMock}
	ts, srv, _ := setupSuiteServer(t, baseMock)
	srv.worker = mock
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Admin", "email": "admin@quesail.io", "password": "AdminPass123!",
	})
	if resp.StatusCode != http.StatusCreated {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/projects", boot.AccessToken, map[string]any{
		"projCode": "websync", "projName": "WebSync",
	})
	if resp.StatusCode != http.StatusCreated {
		t.Fatalf("create project failed (%d): %s", resp.StatusCode, string(raw))
	}
	var projOut struct {
		Project db.Project `json:"project"`
	}
	_ = json.Unmarshal(raw, &projOut)

	createAsset := func(name, env string) db.Asset {
		t.Helper()
		r, body := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
			"projectId": projOut.Project.ID, "assetName": name, "assetKind": "database",
			"driverKey": "postgresql", "envTier": env, "host": "127.0.0.1", "port": 5432, "dbName": "appdb",
		})
		if r.StatusCode != http.StatusCreated {
			t.Fatalf("create asset %s failed (%d): %s", name, r.StatusCode, string(body))
		}
		var out struct {
			Asset db.Asset `json:"asset"`
		}
		_ = json.Unmarshal(body, &out)
		return out.Asset
	}

	devAsset := createAsset("ws-dev", "dev")
	prodAsset := createAsset("ws-prod", "prod")

	// Export dictionary
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+devAsset.ID+"/export-dictionary", boot.AccessToken, map[string]any{"schema": "public"})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "public") {
		t.Fatalf("export-dictionary failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Full-text search
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+devAsset.ID+"/fulltext-search", boot.AccessToken, map[string]any{"schema": "public", "query": "vip"})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "orders") {
		t.Fatalf("fulltext-search failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Rename plan
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+devAsset.ID+"/rename-namespace/plan", boot.AccessToken, map[string]any{"kind": "schema", "oldName": "s1", "newName": "s2"})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "ALTER SCHEMA") {
		t.Fatalf("rename plan failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Rename execute blocked on prod without ticket
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+prodAsset.ID+"/rename-namespace/execute", boot.AccessToken, map[string]any{"kind": "schema", "oldName": "s1", "newName": "s2", "confirmed": true})
	if resp.StatusCode != http.StatusForbidden {
		t.Fatalf("expected 403 on prod rename execute, got %d: %s", resp.StatusCode, string(raw))
	}

	// Rename execute succeeds on dev with confirmation
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+devAsset.ID+"/rename-namespace/execute", boot.AccessToken, map[string]any{"kind": "schema", "oldName": "s1", "newName": "s2", "confirmed": true})
	if resp.StatusCode != http.StatusOK || !mock.lastRenameConfirmed {
		t.Fatalf("dev rename execute failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Column impact
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+devAsset.ID+"/column-impact", boot.AccessToken, map[string]any{"schema": "public", "table": "orders", "column": "user_id"})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "1 reference") {
		t.Fatalf("column-impact failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Batch object SQL
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+devAsset.ID+"/batch-object-sql", boot.AccessToken, map[string]any{"schema": "public", "objectKind": "table", "action": "truncate", "names": []string{"a", "b"}})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "TRUNCATE") {
		t.Fatalf("batch-object-sql failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Profile result
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+devAsset.ID+"/profile-result", boot.AccessToken, map[string]any{"columns": []string{"id"}, "rows": [][]any{{1}, {2}}})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), `"totalRows":2`) {
		t.Fatalf("profile-result failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Procedural RVSDG conversion
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/sql/convert-procedural", boot.AccessToken, map[string]any{"sourceDialect": "oracle", "targetDialect": "postgresql", "sql": "BEGIN NULL; END;"})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "converted to postgresql") {
		t.Fatalf("convert-procedural failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Expired password change updates encrypted secret blob without leaking plaintext
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets/"+devAsset.ID+"/change-expired-password", boot.AccessToken, map[string]any{
		"oldPassword":     "oldSecret!",
		"newPassword":     "NewStrongPass#2026",
		"confirmPassword": "NewStrongPass#2026",
	})
	if resp.StatusCode != http.StatusOK || !mock.lastPwdChanged {
		t.Fatalf("change-expired-password failed (%d): %s", resp.StatusCode, string(raw))
	}
	if strings.Contains(string(raw), "NewStrongPass#2026") {
		t.Fatalf("response must never echo plaintext password: %s", string(raw))
	}
	updated, err := srv.store.GetAssetByID(context.Background(), devAsset.ID)
	if err != nil || updated.SecretBlob == "" || strings.Contains(updated.SecretBlob, "NewStrongPass#2026") {
		t.Fatalf("expected encrypted secret blob update, got err=%v blobLen=%d", err, len(updated.SecretBlob))
	}
	var sec map[string]any
	if decErr := srv.vault.DecryptJSON(updated.SecretBlob, &sec); decErr != nil || sec["password"] != "NewStrongPass#2026" {
		t.Fatalf("decrypted password mismatch: err=%v sec=%v", decErr, sec)
	}

	// Scan PII (redacted)
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+devAsset.ID+"/scan-pii", boot.AccessToken, map[string]any{"schema": "public", "sampleRowsPerTable": 50})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "138****1234") {
		t.Fatalf("scan-pii failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Object Storage preview + prod delete guard
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+devAsset.ID+"/object-storage", boot.AccessToken, map[string]any{"action": "preview_object", "bucket": "logs", "key": "a.parquet"})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "duckdbSql") {
		t.Fatalf("object-storage preview failed (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+prodAsset.ID+"/object-storage", boot.AccessToken, map[string]any{"action": "delete", "bucket": "logs", "key": "a.parquet"})
	if resp.StatusCode != http.StatusForbidden {
		t.Fatalf("expected 403 on prod object-storage delete, got %d: %s", resp.StatusCode, string(raw))
	}

	// Vector Op
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+devAsset.ID+"/vector-op", boot.AccessToken, map[string]any{"action": "command", "collection": "docs", "command": map[string]any{"op": "search"}})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "doc1") {
		t.Fatalf("vector-op failed (%d): %s", resp.StatusCode, string(raw))
	}

	// SQL Override (format with dialectOverride)
	baseMock.FormatSQLFn = func(_ context.Context, p worker.FormatSQLParams) (worker.FormatSQLResult, error) {
		return worker.FormatSQLResult{FormattedSQL: "-- " + p.DialectOverride + "\n" + p.SQL}, nil
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+devAsset.ID+"/sql-override", boot.AccessToken, map[string]any{"action": "format", "sql": "select 1", "dialectOverride": "oracle", "indentCaseBranches": true})
	if resp.StatusCode != http.StatusOK || !strings.Contains(string(raw), "-- oracle") {
		t.Fatalf("sql-override format failed (%d): %s", resp.StatusCode, string(raw))
	}
}
