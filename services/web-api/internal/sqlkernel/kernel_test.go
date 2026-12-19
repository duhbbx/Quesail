package sqlkernel

import (
	"encoding/json"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
)

func findBuildLib(t *testing.T) string {
	t.Helper()
	if env := os.Getenv("QUESAIL_SQL_C_LIB"); env != "" {
		return env
	}
	name := "libquesail_sql_c.so"
	if runtime.GOOS == "darwin" {
		name = "libquesail_sql_c.dylib"
	}
	p, err := filepath.Abs(filepath.Join("..", "..", "..", "..", "build", name))
	if err == nil {
		if _, stErr := os.Stat(p); stErr == nil {
			return p
		}
	}
	return ""
}

func TestSQLKernelAllOperations(t *testing.T) {
	lib := findBuildLib(t)
	if lib == "" {
		t.Skip("libquesail_sql_c not built; skipping native C ABI test")
	}
	t.Setenv("QUESAIL_SQL_C_LIB", lib)
	k := Default()
	if !k.Available() {
		t.Fatalf("expected sqlkernel to load %s", lib)
	}
	if k.ABIVersion() != 1 {
		t.Fatalf("unexpected ABI version %d", k.ABIVersion())
	}

	// 1. ParseCST
	cstResp, err := k.ParseCST(ParseCSTRequest{
		Dialect: "postgresql",
		SQL:     "SELECT id FROM users WHERE id = 1;",
	})
	if err != nil || !cstResp.OK || !cstResp.SyntaxValid {
		t.Fatalf("ParseCST failed: err=%v resp=%+v", err, cstResp)
	}
	if !strings.Contains(string(cstResp.CST), "SelectClause") {
		t.Fatalf("expected SelectClause in CST: %s", string(cstResp.CST))
	}

	// 2. Lint with YAML custom rule pack
	yamlPack := `
customRules:
  - id: team.ban_nvl
    kind: banned_function
    severity: error
    functions: [NVL]
    message: "Use COALESCE instead of {{match}}"
    quickFix:
      title: "Replace with COALESCE"
      position: replace
      replacement: "COALESCE"
`
	lintResp, err := k.Lint(LintRequest{
		Dialect:        "oracle",
		SQL:            "SELECT NVL(name, 'x') FROM customers",
		LintConfigYAML: yamlPack,
	})
	if err != nil || !lintResp.OK || !lintResp.Blocked {
		t.Fatalf("Lint failed: err=%v resp=%+v", err, lintResp)
	}
	found := false
	for _, d := range lintResp.Diagnostics {
		if d.RuleID == "team.ban_nvl" && len(d.QuickFixes) > 0 {
			found = true
		}
	}
	if !found {
		t.Fatalf("expected team.ban_nvl with quickFix, got %+v", lintResp.Diagnostics)
	}

	// 3. Format
	fmtResp, err := k.Format(FormatRequest{
		Dialect: "postgresql",
		SQL:     "select a,b from t where a=1",
		Preset:  "Readable",
	})
	if err != nil || !fmtResp.OK || !strings.Contains(fmtResp.SQL, "SELECT") {
		t.Fatalf("Format failed: err=%v resp=%+v", err, fmtResp)
	}

	// 4. Complete
	off := 9
	cmpResp, err := k.Complete(CompleteRequest{
		Dialect: "postgresql",
		SQL:     "SELECT o. FROM orders o",
		Offset:  &off,
		Catalog: &Catalog{Tables: []CatalogTable{{
			Name:    "orders",
			Columns: []CatalogColumn{{Name: "order_id", Type: "int"}, {Name: "status", Type: "text"}},
		}}},
	})
	if err != nil || !cmpResp.OK || len(cmpResp.Items) == 0 {
		t.Fatalf("Complete failed: err=%v resp=%+v", err, cmpResp)
	}

	// 5. Convert
	convResp, err := k.Convert(ConvertRequest{
		SourceDialect: "mysql",
		TargetDialect: "postgresql",
		SQL:           "SELECT `id` FROM `users` LIMIT 5;",
		Mode:          "portable",
	})
	if err != nil || !convResp.OK || !strings.Contains(convResp.SQL, `"id"`) {
		t.Fatalf("Convert failed: err=%v resp=%+v", err, convResp)
	}

	// 6. Optimize
	rows := int64(50000)
	optResp, err := k.Optimize(OptimizeRequest{
		Dialect: "postgresql",
		SQL:     "SELECT id FROM orders WHERE id = 1",
		Catalog: &Catalog{Tables: []CatalogTable{{
			Name:    "orders",
			Rows:    &rows,
			Columns: []CatalogColumn{{Name: "id", Type: "int"}},
		}}},
	})
	if err != nil || !optResp.OK || len(optResp.BestPlan) == 0 {
		t.Fatalf("Optimize failed: err=%v resp=%+v", err, optResp)
	}

	// 7. ExplainFeedback
	fbResp, err := k.ExplainFeedback(ExplainFeedbackRequest{
		Dialect:     "postgresql",
		SQL:         "SELECT id FROM orders WHERE id = 1",
		ExplainText: "Seq Scan on orders  (cost=0.00..250.00 rows=100 width=4) (actual time=0.01..5.10 rows=4200 loops=1)",
		Catalog: &Catalog{Tables: []CatalogTable{{
			Name:    "orders",
			Rows:    &rows,
			Columns: []CatalogColumn{{Name: "id", Type: "int"}},
		}}},
	})
	if err != nil || !fbResp.OK || !fbResp.Parsed {
		t.Fatalf("ExplainFeedback failed: err=%v resp=%+v", err, fbResp)
	}
	var raw map[string]any
	if err := json.Unmarshal(fbResp.CalibratedTables, &raw); err == nil {
		// CalibratedTables is an array; ignoring object unmarshal error.
		_ = raw
	}
}
