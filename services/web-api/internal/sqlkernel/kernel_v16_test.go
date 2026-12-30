package sqlkernel

import (
	"fmt"
	"strings"
	"testing"
)

func boolPtr(v bool) *bool { return &v }

func TestV16Operations(t *testing.T) {
	lib := findBuildLib(t)
	if lib == "" {
		t.Skip("libquesail_sql_c not built; skipping native v16 C ABI test")
	}
	t.Setenv("QUESAIL_SQL_C_LIB", lib)
	k := Default()
	if !k.Available() {
		t.Fatalf("expected sqlkernel to load %s", lib)
	}

	cat := &V16Catalog{
		Tables: []V16CatalogTable{
			{
				Name:       "users",
				PrimaryKey: []string{"id"},
				Columns: []V16CatalogColumn{
					{Name: "id", Type: "int", Nullable: boolPtr(false)},
					{Name: "name", Type: "varchar", Nullable: boolPtr(true)},
				},
			},
			{
				Name:       "orders",
				PrimaryKey: []string{"id"},
				Columns: []V16CatalogColumn{
					{Name: "id", Type: "int", Nullable: boolPtr(false)},
					{Name: "user_id", Type: "int", Nullable: boolPtr(false)},
					{Name: "amount", Type: "int", Nullable: boolPtr(true)},
					{Name: "created_at", Type: "varchar", Nullable: boolPtr(true)},
				},
				ForeignKeys: []V16CatalogForeignKey{
					{Columns: []string{"user_id"}, RefTable: "users", RefColumns: []string{"id"}},
				},
			},
		},
	}

	// 1. validate_ai_sql with auto-repair
	aiResp, err := k.ValidateAiSQL(ValidateAIRequest{
		Dialect: "postgresql",
		SQL:     "SELECT usr_id, amnt FROM orders",
		Catalog: cat,
	})
	if err != nil || !aiResp.OK || !aiResp.AutoRepaired || aiResp.RepairedSQL != "SELECT user_id, amount FROM orders" {
		t.Fatalf("ValidateAiSQL unexpected: err=%v resp=%+v", err, aiResp)
	}

	// 2. check_equivalence with counterexample synthesis
	eqResp, err := k.CheckEquivalence(CheckEquivalenceRequest{
		Dialect: "postgresql",
		LHSSQL:  "SELECT COUNT(*) FROM orders",
		RHSSQL:  "SELECT COUNT(amount) FROM orders",
		Catalog: cat,
	})
	if err != nil || !eqResp.OK || eqResp.Status != "proven_not_equivalent" || !eqResp.Counterexample.Found {
		t.Fatalf("CheckEquivalence unexpected: err=%v resp=%+v", err, eqResp)
	}

	// 3. deep_lint + Ast-Grep Pattern DSL
	lintResp, err := k.DeepLint(DeepLintRequest{
		Dialect:    "mysql",
		SQL:        "SELECT NVL(amount, 0) FROM orders WHERE YEAR(created_at) = 2025",
		PatternDSL: "rule no-nvl\ntitle: Use COALESCE\npattern: NVL($A, $B)\nrewrite: COALESCE($A, $B)\n",
		Catalog:    cat,
	})
	if err != nil || !lintResp.OK || len(lintResp.Diagnostics) < 2 {
		t.Fatalf("DeepLint unexpected: err=%v resp=%+v", err, lintResp)
	}

	// 4. infer_format_style
	styleResp, err := k.InferFormatStyle(InferFormatStyleRequest{
		Dialect: "postgresql",
		Samples: []string{"select\n    id\n    , name\nfrom users\nwhere id = 1;\n"},
	})
	if err != nil || !styleResp.OK || styleResp.Confidence < 0.9 || styleResp.StyleJSON == "" {
		t.Fatalf("InferFormatStyle unexpected: err=%v resp=%+v", err, styleResp)
	}

	// 5. fk_join_suggestions
	fkResp, err := k.FkJoinSuggestions(FkJoinSuggestionsRequest{
		Dialect: "postgresql",
		SQL:     "SELECT * FROM orders",
		Catalog: cat,
	})
	if err != nil || !fkResp.OK || len(fkResp.Suggestions) == 0 || fkResp.Suggestions[0].TargetTable != "users" {
		t.Fatalf("FkJoinSuggestions unexpected: err=%v resp=%+v", err, fkResp)
	}

	// 6. dirty_format
	src := "select a,b from keep_one;\nselect id,amount from fmt_two where id=1;\n"
	idx := strings.Index(src, "fmt_two")
	fmtResp, err := k.DirtyFormat(DirtyFormatRequest{
		Dialect:     "postgresql",
		SQL:         src,
		DirtyRanges: []ByteRange{{Begin: idx, End: idx + 7}},
	})
	if err != nil || !fmtResp.OK || fmtResp.FormattedStatementCount != 1 || fmtResp.UntouchedStatementCount != 1 {
		t.Fatalf("DirtyFormat unexpected: err=%v resp=%+v", err, fmtResp)
	}
	if !strings.Contains(fmtResp.SQL, "select a,b from keep_one;") {
		t.Fatalf("expected untouched statement verbatim, got: %s", fmtResp.SQL)
	}
}

func TestV16Wave2Operations(t *testing.T) {
	lib := findBuildLib(t)
	if lib == "" {
		t.Skip("libquesail_sql_c not built; skipping native v16 wave2 C ABI test")
	}
	t.Setenv("QUESAIL_SQL_C_LIB", lib)
	k := Default()
	if !k.Available() {
		t.Fatalf("expected sqlkernel to load %s", lib)
	}

	cat := &V16Catalog{
		Tables: []V16CatalogTable{
			{
				Name:       "users",
				PrimaryKey: []string{"id"},
				Columns: []V16CatalogColumn{
					{Name: "id", Type: "int", Nullable: boolPtr(false)},
					{Name: "name", Type: "varchar", Nullable: boolPtr(true)},
				},
			},
			{
				Name:       "orders",
				PrimaryKey: []string{"id"},
				Columns: []V16CatalogColumn{
					{Name: "id", Type: "int", Nullable: boolPtr(false)},
					{Name: "user_id", Type: "int", Nullable: boolPtr(false)},
					{Name: "amount", Type: "int", Nullable: boolPtr(true)},
					{Name: "status", Type: "varchar", Nullable: boolPtr(true)},
				},
				ForeignKeys: []V16CatalogForeignKey{
					{Columns: []string{"user_id"}, RefTable: "users", RefColumns: []string{"id"}},
				},
			},
		},
	}

	// 1. workload_index_plan
	idxResp, err := k.WorkloadIndexPlan(WorkloadIndexPlanRequest{
		Dialect: "postgresql",
		Catalog: cat,
		Queries: []WorkloadQueryInput{
			{SQL: "SELECT id, amount FROM orders WHERE user_id = 1 AND status = 'paid'", Weight: 10},
			{SQL: "SELECT id FROM orders WHERE user_id = 2", Weight: 5},
		},
		ExistingIndexes: []ExistingIndexInput{
			{IndexName: "idx_orders_pk_dup", TableName: "orders", KeyColumns: []string{"id"}},
		},
	})
	if err != nil || !idxResp.OK || len(idxResp.RedundantExistingIndexes) == 0 {
		t.Fatalf("WorkloadIndexPlan unexpected: err=%v resp=%+v", err, idxResp)
	}

	// 2. semantic_optimize
	sqoResp, err := k.SemanticOptimize(SemanticOptimizeRequest{
		Dialect: "postgresql",
		Catalog: cat,
		SQL:     "SELECT o.id FROM orders o JOIN users u ON o.user_id = u.id",
	})
	if err != nil || !sqoResp.OK {
		t.Fatalf("SemanticOptimize unexpected: err=%v resp=%+v", err, sqoResp)
	}

	// 3. multi_dialect_extract
	mdResp, err := k.MultiDialectExtract(MultiDialectExtractRequest{
		Dialect: "postgresql",
		Catalog: cat,
		SQL:     "SELECT id, COUNT(*) FROM orders GROUP BY id",
		Targets: []string{"postgresql", "mysql", "oracle", "sqlserver"},
	})
	if err != nil || !mdResp.OK || len(mdResp.Targets) != 4 {
		t.Fatalf("MultiDialectExtract unexpected: err=%v resp=%+v", err, mdResp)
	}

	// 4. procedural_deep_lower
	plResp, err := k.ProceduralDeepLower(ProceduralDeepLowerRequest{
		SourceDialect: "oracle",
		TargetDialect: "postgresql",
		SQL:           "DECLARE PRAGMA AUTONOMOUS_TRANSACTION; BEGIN RAISE_APPLICATION_ERROR(-20001, 'boom'); EXCEPTION WHEN DUP_VAL_ON_INDEX THEN NULL; END;",
	})
	if err != nil || !plResp.OK || !plResp.HandledAutonomousTx || !plResp.MappedErrorCodes {
		t.Fatalf("ProceduralDeepLower unexpected: err=%v resp=%+v", err, plResp)
	}

	// 5. diff_test_synth
	diffResp, err := k.DiffTestSynth(DiffTestSynthRequest{
		SourceDialect: "oracle",
		TargetDialect: "postgresql",
		SourceSQL:     "SELECT id, note FROM orders WHERE note = '' ORDER BY id",
		TargetSQL:     "SELECT id, note FROM orders WHERE note = '' ORDER BY id",
		Catalog:       cat,
	})
	if err != nil || !diffResp.OK || len(diffResp.Hazards) == 0 || len(diffResp.SeedInserts) == 0 {
		t.Fatalf("DiffTestSynth unexpected: err=%v resp=%+v", err, diffResp)
	}
}

func TestV17MigrationSafetyAndSmtEquivalence(t *testing.T) {
	lib := findBuildLib(t)
	if lib == "" {
		t.Skip("libquesail_sql_c not built; skipping native v17 C ABI test")
	}
	t.Setenv("QUESAIL_SQL_C_LIB", lib)
	k := Default()
	if !k.Available() {
		t.Fatalf("expected sqlkernel to load %s", lib)
	}

	// 1. Safe reversible migration (CREATE TABLE + CREATE INDEX CONCURRENTLY)
	safeResp, err := k.ProveMigrationSafety(MigrationSafetyRequest{
		Dialect: "postgresql",
		SQL:     "CREATE TABLE invoices (id INT NOT NULL, amount DECIMAL(10, 2)); CREATE INDEX CONCURRENTLY idx_invoices_amount ON invoices (amount);",
	})
	if err != nil || !safeResp.OK || !safeResp.ZeroDowntimeSafe || !safeResp.Reversible || !safeResp.RoundTripEquivalent || len(safeResp.DownMigrationStatements) == 0 {
		t.Fatalf("ProveMigrationSafety (safe) unexpected: err=%v resp=%+v", err, safeResp)
	}

	// 2. Unsafe migration (NOT NULL without DEFAULT, blocking index, destructive drop, broken view)
	cat := &V16Catalog{
		Tables: []V16CatalogTable{
			{
				Name:       "orders",
				PrimaryKey: []string{"id"},
				Columns: []V16CatalogColumn{
					{Name: "id", Type: "int", Nullable: boolPtr(false)},
					{Name: "amount", Type: "decimal", Nullable: boolPtr(true)},
					{Name: "legacy_note", Type: "varchar", Nullable: boolPtr(true)},
				},
			},
		},
	}
	unsafeResp, err := k.ProveMigrationSafety(MigrationSafetyRequest{
		Dialect: "postgresql",
		Catalog: cat,
		SQL:     "ALTER TABLE orders ADD COLUMN tenant_id INT NOT NULL; CREATE INDEX idx_orders_amount ON orders (amount); ALTER TABLE orders DROP COLUMN legacy_note;",
		ExistingViews: []MigrationViewDependency{
			{ViewName: "v_orders_legacy", DefinitionSQL: "SELECT id, legacy_note FROM orders"},
		},
	})
	if err != nil || !unsafeResp.OK || unsafeResp.ZeroDowntimeSafe || len(unsafeResp.Hazards) < 3 {
		t.Fatalf("ProveMigrationSafety (unsafe) unexpected: err=%v resp=%+v", err, unsafeResp)
	}

	// 3. SMT LRA separating witness on DECIMAL (5.5 satisfies > 5 AND < 10 but not BETWEEN 6 AND 9)
	decCat := &V16Catalog{
		Tables: []V16CatalogTable{
			{
				Name: "metrics",
				Columns: []V16CatalogColumn{
					{Name: "id", Type: "int", Nullable: boolPtr(false)},
					{Name: "amount", Type: "decimal", Nullable: boolPtr(false)},
				},
			},
		},
	}
	decResp, err := k.CheckEquivalence(CheckEquivalenceRequest{
		Dialect: "postgresql",
		Catalog: decCat,
		LHSSQL:  "SELECT id FROM metrics WHERE amount BETWEEN 6 AND 9",
		RHSSQL:  "SELECT id FROM metrics WHERE amount > 5 AND amount < 10",
	})
	if err != nil || !decResp.OK || decResp.Status != "proven_not_equivalent" || !decResp.Counterexample.Found {
		t.Fatalf("SMT DECIMAL CheckEquivalence unexpected: err=%v resp=%+v", err, decResp)
	}
	foundWitness := false
	for _, tbl := range decResp.Counterexample.InputTables {
		for _, row := range tbl.Rows {
			for _, cell := range row {
				if cell != nil && strings.Contains(fmt.Sprint(cell), "5.5") {
					foundWitness = true
				}
			}
		}
	}
	if !foundWitness && !strings.Contains(decResp.Counterexample.Explanation, "5.5") {
		t.Fatalf("expected 5.5 separating witness in DECIMAL counterexample, got: %+v", decResp.Counterexample)
	}

	// 4. SMT LIA equivalence proof on INT (id BETWEEN 6 AND 9 <=> id > 5 AND id < 10)
	intResp, err := k.CheckEquivalence(CheckEquivalenceRequest{
		Dialect: "postgresql",
		Catalog: decCat,
		LHSSQL:  "SELECT id FROM metrics WHERE id BETWEEN 6 AND 9",
		RHSSQL:  "SELECT id FROM metrics WHERE id > 5 AND id < 10",
	})
	if err != nil || !intResp.OK || intResp.Status != "proven_equivalent" {
		t.Fatalf("SMT INT CheckEquivalence unexpected: err=%v resp=%+v", err, intResp)
	}
}
