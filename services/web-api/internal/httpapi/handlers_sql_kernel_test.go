package httpapi

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/sqlkernel"
)

func TestHandleSQLKernelEndpoints(t *testing.T) {
	srv := &Server{}

	// 1. Status endpoint always returns HTTP 200
	req := httptest.NewRequest(http.MethodGet, "/api/v1/sql/kernel/status", nil)
	rec := httptest.NewRecorder()
	srv.handleSQLKernelStatus(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("status expected 200, got %d", rec.Code)
	}

	// 2. Lint endpoint works BOTH with native kernel AND fallback
	body, _ := json.Marshal(map[string]any{
		"dialect": "postgresql",
		"sql":     "SELECT * FROM orders;",
		"lintConfigYaml": "customRules:\n" +
			"  - id: team.no_cross_join\n" +
			"    kind: banned_keyword\n" +
			"    keywords: [\"CROSS JOIN\"]\n" +
			"    severity: warning\n",
	})
	req = httptest.NewRequest(http.MethodPost, "/api/v1/sql/lint", bytes.NewReader(body))
	rec = httptest.NewRecorder()
	srv.handleSQLKernelLint(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("lint expected 200, got %d body=%s", rec.Code, rec.Body.String())
	}

	if !sqlkernel.Default().Available() {
		t.Log("native kernel unavailable; verified graceful go_fallback on /api/v1/sql/lint")
		return
	}

	// 3. ParseCST via native kernel
	pBody, _ := json.Marshal(map[string]any{"dialect": "postgresql", "sql": "SELECT 1;"})
	req = httptest.NewRequest(http.MethodPost, "/api/v1/sql/parse-cst", bytes.NewReader(pBody))
	rec = httptest.NewRecorder()
	srv.handleSQLKernelParseCST(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("parse-cst expected 200, got %d body=%s", rec.Code, rec.Body.String())
	}

	// 4. Format via native kernel
	fBody, _ := json.Marshal(map[string]any{"dialect": "postgresql", "sql": "select a from t"})
	req = httptest.NewRequest(http.MethodPost, "/api/v1/sql/format", bytes.NewReader(fBody))
	rec = httptest.NewRecorder()
	srv.handleSQLKernelFormat(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("format expected 200, got %d body=%s", rec.Code, rec.Body.String())
	}

	// 5. Convert via native kernel
	cBody, _ := json.Marshal(map[string]any{
		"sourceDialect": "mysql",
		"targetDialect": "postgresql",
		"sql":           "SELECT `id` FROM `t` LIMIT 1;",
	})
	req = httptest.NewRequest(http.MethodPost, "/api/v1/sql/convert", bytes.NewReader(cBody))
	rec = httptest.NewRecorder()
	srv.handleSQLKernelConvert(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("convert expected 200, got %d body=%s", rec.Code, rec.Body.String())
	}
}
