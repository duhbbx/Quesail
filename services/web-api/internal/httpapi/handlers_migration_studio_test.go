package httpapi

import (
	"archive/zip"
	"bytes"
	"context"
	"encoding/json"
	"mime/multipart"
	"net/http"
	"net/http/httptest"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func bootstrapAndCreateTwoAssets(t *testing.T, ts *httptest.Server, devTargetReadOnly bool, targetEnv string) (string, string, string) {
	t.Helper()
	client := ts.Client()
	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Super Admin", "email": "admin@quesail.io", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	createAsset := func(name, driver, env string, readOnly bool) string {
		resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
			"assetName":  name,
			"assetKind":  "database",
			"driverKey":  driver,
			"host":       "127.0.0.1",
			"port":       5432,
			"dbName":     "appdb",
			"username":   "tester",
			"password":   "secret123",
			"envTier":    env,
			"readOnly":   readOnly,
			"tlsEnabled": false,
		})
		if resp.StatusCode != 201 {
			t.Fatalf("create asset %s failed (%d): %s", name, resp.StatusCode, string(raw))
		}
		var out struct {
			Asset db.Asset `json:"asset"`
		}
		_ = json.Unmarshal(raw, &out)
		return out.Asset.ID
	}

	srcID := createAsset("src-ora", "oracle", "dev", false)
	tgtID := createAsset("tgt-pg", "postgresql", targetEnv, devTargetReadOnly)
	return boot.AccessToken, srcID, tgtID
}

func TestMigrationStudioSQLAssessAndSlowLogZip(t *testing.T) {
	var captured worker.SQLBatchAssessParams
	mockW := &worker.MockClient{
		MigrationHooks: worker.MockMigrationHooks{
			SQLBatchAssessFn: func(_ context.Context, p worker.SQLBatchAssessParams) (worker.SQLBatchAssessResult, error) {
				captured = p
				return worker.SQLBatchAssessResult{
					SourceDialect:      p.SourceDriver,
					TargetDialect:      p.TargetDriver,
					Mode:               p.Mode,
					TotalFiles:         len(p.Items),
					TotalStatements:    len(p.Items),
					AutoRewrittenCount: len(p.Items),
					CompatibilityScore: 95,
					OverallFidelity:    "SemanticallyEquivalent",
				}, nil
			},
		},
	}

	ts, _, _ := setupTestServerWithMock(t, mockW)
	token, _, _ := bootstrapAndCreateTwoAssets(t, ts, false, "dev")
	client := ts.Client()

	// 1. JSON SQL batch assess
	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/migration/sql-assess", token, map[string]any{
		"sourceDriver":          "oracle",
		"targetDriver":          "postgresql",
		"mode":                  "portable",
		"enableCanonicalMatrix": true,
		"topologicalSchema":     true,
		"sql":                   "SELECT SYSDATE FROM DUAL;",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("sql-assess JSON failed (%d): %s", resp.StatusCode, string(raw))
	}
	if captured.SourceDriver != "oracle" || captured.TargetDriver != "postgresql" || !captured.TopologicalSchema || len(captured.Items) != 1 {
		t.Fatalf("unexpected captured JSON assess params: %+v", captured)
	}

	// 2. Multipart zip + MySQL slow-query log upload
	var zipBuf bytes.Buffer
	zw := zip.NewWriter(&zipBuf)
	f1, _ := zw.Create("queries/slow.log")
	_, _ = f1.Write([]byte("# Time: 2026-12-18T10:00:00Z\n# Query_time: 1.500\nSET timestamp=1700000000;\nSELECT NVL(a, 0) FROM t1;\n"))
	f2, _ := zw.Create("ddl/schema.sql")
	_, _ = f2.Write([]byte("CREATE TABLE t1 (id NUMBER(10));"))
	f3, _ := zw.Create("__MACOSX/._junk.sql")
	_, _ = f3.Write([]byte("ignore"))
	_ = zw.Close()

	var body bytes.Buffer
	mw := multipart.NewWriter(&body)
	_ = mw.WriteField("sourceDriver", "oracle")
	_ = mw.WriteField("targetDriver", "postgresql")
	_ = mw.WriteField("mode", "portable")
	fw, _ := mw.CreateFormFile("files", "bundle.zip")
	_, _ = fw.Write(zipBuf.Bytes())
	_ = mw.Close()

	req, _ := http.NewRequest(http.MethodPost, ts.URL+"/api/v1/migration/sql-assess", &body)
	req.Header.Set("Authorization", "Bearer "+token)
	req.Header.Set("Content-Type", mw.FormDataContentType())
	mResp, err := client.Do(req)
	if err != nil {
		t.Fatalf("multipart post failed: %v", err)
	}
	defer mResp.Body.Close()
	if mResp.StatusCode != 200 {
		t.Fatalf("sql-assess multipart status %d", mResp.StatusCode)
	}
	if len(captured.Items) != 2 {
		t.Fatalf("expected 2 extracted files from zip, got %d (%+v)", len(captured.Items), captured.Items)
	}
	if captured.Items[0].SQL != "SELECT NVL(a, 0) FROM t1;" {
		t.Fatalf("unexpected extracted slow log SQL: %q", captured.Items[0].SQL)
	}
}

func TestMigrationStudioLiveWizardAndProdDryRunGuard(t *testing.T) {
	var seenExecuteParams []worker.MigrationExecuteParams
	mockW := &worker.MockClient{
		MigrationHooks: worker.MockMigrationHooks{
			MigrationExecuteFn: func(_ context.Context, p worker.MigrationExecuteParams) (worker.MigrationExecuteResult, error) {
				seenExecuteParams = append(seenExecuteParams, p)
				return worker.MigrationExecuteResult{
					DryRun:           p.DryRun,
					OK:               true,
					TotalObjects:     1,
					SucceededObjects: 1,
					GeneratedSQL:     "CREATE TABLE tgt.orders (id BIGINT);",
				}, nil
			},
		},
	}

	ts, _, _ := setupTestServerWithMock(t, mockW)
	token, srcID, devTgtID := bootstrapAndCreateTwoAssets(t, ts, false, "dev")
	client := ts.Client()

	// Schemas
	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/migration/schemas", token, map[string]any{
		"assetId": srcID,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("schemas failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Assess
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/migration/assess", token, map[string]any{
		"sourceAssetId": srcID,
		"targetAssetId": devTgtID,
		"sourceSchemas": []string{"public"},
		"targetSchema":  "tgt",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("assess failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Plan
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/migration/plan", token, map[string]any{
		"sourceAssetId": srcID,
		"targetAssetId": devTgtID,
		"sourceSchemas": []string{"public"},
		"targetSchema":  "tgt",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("plan failed (%d): %s", resp.StatusCode, string(raw))
	}

	// Execute against dev (dryRun: false allowed)
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/migration/execute", token, map[string]any{
		"sourceAssetId": srcID,
		"targetAssetId": devTgtID,
		"sourceSchemas": []string{"public"},
		"targetSchema":  "tgt",
		"dryRun":        false,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("execute dev failed (%d): %s", resp.StatusCode, string(raw))
	}
	if len(seenExecuteParams) != 1 || seenExecuteParams[0].DryRun {
		t.Fatalf("expected dev execute with DryRun=false, got %+v", seenExecuteParams)
	}

	// Create prod target asset and verify Dry-Run is forced even if client requests dryRun=false
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", token, map[string]any{
		"assetName":  "prod-pg",
		"assetKind":  "database",
		"driverKey":  "postgresql",
		"host":       "127.0.0.1",
		"port":       5432,
		"dbName":     "prod_app",
		"username":   "tester",
		"password":   "secret123",
		"envTier":    "prod",
		"readOnly":   false,
		"tlsEnabled": false,
	})
	if resp.StatusCode != 201 {
		t.Fatalf("create prod asset failed (%d): %s", resp.StatusCode, string(raw))
	}
	var prodOut struct {
		Asset db.Asset `json:"asset"`
	}
	_ = json.Unmarshal(raw, &prodOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/migration/execute", token, map[string]any{
		"sourceAssetId": srcID,
		"targetAssetId": prodOut.Asset.ID,
		"sourceSchemas": []string{"public"},
		"targetSchema":  "tgt",
		"dryRun":        false,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("execute prod failed (%d): %s", resp.StatusCode, string(raw))
	}
	var execOut worker.MigrationExecuteResult
	_ = json.Unmarshal(raw, &execOut)
	if !execOut.DryRun || !execOut.DryRunForced || len(seenExecuteParams) != 2 || !seenExecuteParams[1].DryRun {
		t.Fatalf("expected prod execute to force DryRun=true, got res=%+v params=%+v", execOut, seenExecuteParams[1])
	}
}
