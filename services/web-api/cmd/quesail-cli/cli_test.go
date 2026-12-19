package main

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestQuesailCLILintOfflineSARIFAndFailGate(t *testing.T) {
	tmp := t.TempDir()
	badSQL := filepath.Join(tmp, "bad.sql")
	if err := os.WriteFile(badSQL, []byte("DELETE FROM users;\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	var out, errBuf bytes.Buffer
	code := runCLI([]string{"lint", "--file", badSQL, "--env", "prod", "--fail-on", "error", "--format", "sarif"}, &out, &errBuf)
	if code != 2 {
		t.Fatalf("expected exit 2 on prod DELETE without WHERE, got %d (%s)", code, errBuf.String())
	}
	var sarif sarifReport
	if err := json.Unmarshal(out.Bytes(), &sarif); err != nil {
		t.Fatalf("invalid SARIF JSON: %v\n%s", err, out.String())
	}
	if len(sarif.Runs) != 1 || len(sarif.Runs[0].Results) == 0 {
		t.Fatalf("expected SARIF results, got %+v", sarif)
	}
}

func TestQuesailCLIAssessAndDiffAgainstMockServer(t *testing.T) {
	ts := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/api/v1/migration/sql-assess":
			_ = json.NewEncoder(w).Encode(map[string]any{
				"sourceDialect":      "oracle",
				"targetDialect":      "postgresql",
				"totalStatements":    2,
				"directRunCount":     1,
				"autoRewrittenCount": 1,
				"manualReviewCount":  0,
				"compatibilityScore": 92.5,
			})
		case "/api/v1/er-models/diff":
			_ = json.NewEncoder(w).Encode(map[string]any{
				"diffCount":    1,
				"migrationSql": "ALTER TABLE users ADD COLUMN dept VARCHAR(64);",
			})
		default:
			http.NotFound(w, r)
		}
	}))
	defer ts.Close()

	tmp := t.TempDir()
	sqlFile := filepath.Join(tmp, "mig.sql")
	_ = os.WriteFile(sqlFile, []byte("SELECT SYSDATE FROM DUAL;"), 0o644)
	modelFile := filepath.Join(tmp, "m.qmodel")
	_ = os.WriteFile(modelFile, []byte(`{"tables":[{"name":"users"}]}`), 0o644)

	var out, errBuf bytes.Buffer
	if code := runCLI([]string{"assess", "--server", ts.URL, "--source", "oracle", "--target", "postgresql", "--file", sqlFile, "--min-score", "90"}, &out, &errBuf); code != 0 {
		t.Fatalf("expected exit 0 for 92.5 >= 90, got %d (%s)", code, errBuf.String())
	}
	out.Reset()
	if code := runCLI([]string{"assess", "--server", ts.URL, "--source", "oracle", "--target", "postgresql", "--file", sqlFile, "--min-score", "95"}, &out, &errBuf); code != 2 {
		t.Fatalf("expected exit 2 for 92.5 < 95, got %d", code)
	}
	out.Reset()
	if code := runCLI([]string{"diff", "--server", ts.URL, "--model", modelFile, "--fail-on-diff"}, &out, &errBuf); code != 2 || !strings.Contains(out.String(), "ALTER TABLE") {
		t.Fatalf("expected exit 2 and ALTER TABLE output, got code=%d out=%s", code, out.String())
	}
}

func TestQuesailCLIKernelExtSubcommands(t *testing.T) {
	ts := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/api/v1/sql/explain-calibrate":
			_ = json.NewEncoder(w).Encode(map[string]any{
				"ok":              true,
				"engine":          "quesail_sql_c",
				"dialect":         "postgresql",
				"parsed":          true,
				"analyzeData":     true,
				"beforeTotalCost": 120.5,
				"afterTotalCost":  480.0,
				"calibratedNodes": 2,
				"drifts": []map[string]any{
					{
						"object":      "orders",
						"kind":        "cardinality_drift",
						"severity":    "warning",
						"localDetail": "estimated=100",
						"liveDetail":  "actual=4200",
					},
				},
				"suggestions": []string{"Run ANALYZE on orders"},
			})
		case "/api/v1/sql/convert":
			_ = json.NewEncoder(w).Encode(map[string]any{
				"ok":                   true,
				"engine":               "quesail_sql_c",
				"sourceDialect":        "oracle",
				"targetDialect":        "postgresql",
				"sql":                  "SELECT CURRENT_TIMESTAMP;",
				"portable":             true,
				"fidelityGrade":        "B",
				"usedIrPipeline":       true,
				"equivalentStatements": 1,
				"semanticRisks": []map[string]any{
					{"statement": 1, "category": "datetime", "level": "approximate", "sourceConstruct": "SYSDATE", "detail": "timezone handling differs"},
				},
				"manualReviewItems": []map[string]any{},
			})
		case "/api/v1/sql/refactor":
			_ = json.NewEncoder(w).Encode(map[string]any{
				"ok":      true,
				"engine":  "quesail_sql_c",
				"dialect": "postgresql",
				"action":  "discover",
				"plans": []map[string]any{
					{"id": "r1", "kind": "extract_cte", "title": "Extract CTE", "applicable": true, "safeToApply": true, "conflicts": []any{}, "fileEdits": []any{}},
				},
			})
		default:
			http.NotFound(w, r)
		}
	}))
	defer ts.Close()

	tmp := t.TempDir()
	sqlFile := filepath.Join(tmp, "q.sql")
	explainFile := filepath.Join(tmp, "explain.txt")
	packFile := filepath.Join(tmp, "rules.yaml")
	_ = os.WriteFile(sqlFile, []byte("SELECT id FROM orders WHERE status = 'PAID';"), 0o644)
	_ = os.WriteFile(explainFile, []byte("Seq Scan on orders (cost=0.00..250.00 rows=100 width=4) (actual time=0.01..5.10 rows=4200 loops=1)"), 0o644)
	_ = os.WriteFile(packFile, []byte("customRules:\n  - id: team.demo\n    kind: banned_function\n    functions: [NVL]\n"), 0o644)

	var out, errBuf bytes.Buffer
	if code := runCLI([]string{"explain-calibrate", "--server", ts.URL, "--dialect", "postgresql", "--file", sqlFile, "--explain", explainFile}, &out, &errBuf); code != 0 || !strings.Contains(out.String(), "BeforeCost: 120.50") {
		t.Fatalf("explain-calibrate failed: code=%d out=%s err=%s", code, out.String(), errBuf.String())
	}

	out.Reset()
	errBuf.Reset()
	if code := runCLI([]string{"convert", "--server", ts.URL, "--dialect", "oracle", "--target", "postgresql", "--file", sqlFile, "--portable", "--report"}, &out, &errBuf); code != 0 || !strings.Contains(out.String(), "Grade: B") || !strings.Contains(out.String(), "SYSDATE") {
		t.Fatalf("convert --portable --report failed: code=%d out=%s err=%s", code, out.String(), errBuf.String())
	}

	out.Reset()
	errBuf.Reset()
	if code := runCLI([]string{"refactor", "--server", ts.URL, "--dialect", "postgresql", "--file", sqlFile}, &out, &errBuf); code != 0 || !strings.Contains(out.String(), "extract_cte") {
		t.Fatalf("refactor failed: code=%d out=%s err=%s", code, out.String(), errBuf.String())
	}

	out.Reset()
	errBuf.Reset()
	if code := runCLI([]string{"lint", "--file", sqlFile, "--rule-pack", packFile, "--fail-on", "none"}, &out, &errBuf); code != 0 {
		t.Fatalf("lint --rule-pack failed: code=%d out=%s err=%s", code, out.String(), errBuf.String())
	}
}
