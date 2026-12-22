package sqlkernel

import (
	"os"
	"testing"
)

func TestSQLKernelRewritePackAndDialectManifest(t *testing.T) {
	if lib := findBuildLib(t); lib != "" {
		t.Setenv("QUESAIL_SQL_C_LIB", lib)
	}
	if os.Getenv("QUESAIL_SQL_C_LIB") == "" {
		t.Skip("QUESAIL_SQL_C_LIB not found")
	}
	c := loadDefaultClient()
	if !c.Available() {
		t.Skip("native sql kernel library unavailable")
	}

	pack := `{
		"name": "ora-to-pg",
		"version": "1.0",
		"rules": [
			{
				"id": "nvl-to-coalesce",
				"title": "NVL to COALESCE",
				"matchKind": "function_call",
				"pattern": "NVL",
				"replacement": "COALESCE(${args})",
				"priority": 100
			}
		]
	}`
	rw, err := c.ApplyRewritePack(ApplyRewritePackRequest{
		SourceDialect: "oracle",
		TargetDialect: "postgresql",
		SQL:           "SELECT NVL(name, 'anon') FROM users;",
		RulePackJSON:  pack,
	})
	if err != nil {
		t.Fatalf("ApplyRewritePack error: %v", err)
	}
	if !rw.OK || rw.RewrittenSQL == "" || len(rw.AppliedEdits) != 1 {
		t.Fatalf("unexpected ApplyRewritePack response: %+v", rw)
	}

	manifest := `{
		"id": "web_custom_pg_v1",
		"displayName": "Web Custom PG",
		"baseDialect": "voltdb",
		"quoteStyle": "double_quote",
		"keywords": ["TIMESLICE_WEB"]
	}`
	reg, err := c.RegisterDialectManifest(manifest)
	if err != nil {
		t.Fatalf("RegisterDialectManifest error: %v", err)
	}
	if !reg.OK || !reg.Registered || reg.ID != "web_custom_pg_v1" {
		t.Fatalf("unexpected RegisterDialectManifest response: %+v", reg)
	}
}
