package sqllint

import "testing"

func TestSQLLintRulesEvaluationAndLines(t *testing.T) {
	sql := `
-- comment with DROP TABLE ignored;
SELECT * FROM orders WHERE name LIKE '%abc';
UPDATE orders SET status = 'PAID';
INSERT INTO orders VALUES (1, 'a');
CREATE TABLE t_bad (
  id INT,
  note VARCHAR(1024)
);
CREATE INDEX idx_wide ON t_bad (a, b, c, d, e, f);
`
	rules := DefaultRules()
	vProd := Evaluate(sql, "prod", rules)
	if len(vProd) < 7 {
		t.Fatalf("expected at least 7 prod violations, got %d: %+v", len(vProd), vProd)
	}

	seen := map[string]Violation{}
	for _, v := range vProd {
		seen[v.RuleID] = v
	}
	if v, ok := seen["forbid_dml_without_where"]; !ok || v.Action != "block" || v.Severity != "error" || v.Line != 4 {
		t.Fatalf("unexpected forbid_dml_without_where violation: %+v", v)
	}
	if v, ok := seen["forbid_select_star"]; !ok || v.Line != 3 {
		t.Fatalf("expected forbid_select_star on line 3, got %+v", v)
	}
	if _, ok := seen["forbid_leading_wildcard_like"]; !ok {
		t.Fatalf("expected forbid_leading_wildcard_like violation")
	}
	if _, ok := seen["forbid_implicit_insert_columns"]; !ok {
		t.Fatalf("expected forbid_implicit_insert_columns violation")
	}
	if _, ok := seen["require_create_primary_key"]; !ok {
		t.Fatalf("expected require_create_primary_key violation")
	}
	if _, ok := seen["max_varchar_length"]; !ok {
		t.Fatalf("expected max_varchar_length violation")
	}
	if _, ok := seen["max_index_columns"]; !ok {
		t.Fatalf("expected max_index_columns violation")
	}
	if _, ok := seen["forbid_drop_truncate"]; ok {
		t.Fatalf("commented DROP TABLE must not trigger forbid_drop_truncate")
	}

	// Dev should turn off select_star / max_varchar_length / max_index_columns by default, keeping DML without WHERE as warn.
	vDev := Evaluate("SELECT * FROM orders;\nUPDATE orders SET a = 1;", "dev", rules)
	if len(vDev) != 1 || vDev[0].RuleID != "forbid_dml_without_where" || vDev[0].Action != "warn" {
		t.Fatalf("unexpected dev violations: %+v", vDev)
	}
}
