package httpapi

import (
	"context"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestSQLPatternDSLPersistenceAndTicketPrecheck(t *testing.T) {
	s := &Server{}
	ctx := context.Background()
	err := s.savePatternDSLConfig(ctx, PatternDSLConfig{
		DSLText:      "rule no-nvl\ntitle: Use COALESCE instead of NVL\nseverity: error\npattern: NVL($A, $B)\nrewrite: COALESCE($A, $B)\n",
		Enabled:      true,
		BlockOnError: true,
		UpdatedBy:    "tester",
	})
	if err != nil {
		t.Fatalf("savePatternDSLConfig failed: %v", err)
	}
	got := s.loadPatternDSLConfig(ctx)
	if !got.Enabled || !got.BlockOnError || !strings.Contains(got.DSLText, "no-nvl") {
		t.Fatalf("unexpected loaded PatternDSLConfig: %+v", got)
	}

	candidates := []string{
		filepath.Join("..", "..", "..", "..", "build-sql", "libquesail_sql_c.dylib"),
		filepath.Join("..", "..", "..", "..", "build-sql", "libquesail_sql_c.so"),
	}
	for _, p := range candidates {
		if _, statErr := os.Stat(p); statErr == nil {
			t.Setenv("QUESAIL_SQL_C_LIB", p)
			break
		}
	}
	violations := s.evaluateSQLLint(ctx, "SELECT NVL(amount, 0) FROM orders WHERE YEAR(created_at) = 2025", "prod")
	foundNvl := false
	for _, v := range violations {
		if strings.Contains(v.Message, "COALESCE") || strings.Contains(strings.ToUpper(v.RuleID), "V16") {
			foundNvl = true
			break
		}
	}
	if os.Getenv("QUESAIL_SQL_C_LIB") != "" && !foundNvl {
		t.Fatalf("expected v16 deep/pattern violation in prod ticket precheck, got: %+v", violations)
	}
}
