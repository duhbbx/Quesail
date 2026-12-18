package ticket

import (
	"context"
	"errors"
	"path/filepath"
	"strings"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/audit"
	"github.com/quesail/quesail/services/web-api/internal/crypto"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func setupDiffTestService(t *testing.T, mockW *worker.MockClient) (*Service, *db.Store, db.User, db.Asset) {
	t.Helper()
	ctx := context.Background()
	st, err := db.Open(ctx, "sqlite", filepath.Join(t.TempDir(), "diff.db"))
	if err != nil {
		t.Fatalf("Open: %v", err)
	}
	t.Cleanup(func() { _ = st.Close() })

	vault, _ := crypto.NewVault(make([]byte, 32))
	sec, _ := vault.EncryptJSON(crypto.SecretBlob{Password: "pw"})
	admin, _ := st.BootstrapSuperAdmin(ctx, "admin", "Admin", "", "h")
	proj, _ := st.CreateProject(ctx, db.Project{ProjCode: "core", ProjName: "Core"}, nil)
	asset, _ := st.CreateAsset(ctx, db.Asset{
		ProjectID: proj.ID, AssetName: "prod-pg", AssetKind: "database", DriverKey: "postgresql",
		EnvTier: "prod", Host: "10.0.0.1", Port: 5432, DBName: "app", Username: "app", SecretBlob: sec,
	})
	svc := NewService(st, vault, mockW, audit.NewService(st))
	return svc, st, admin, asset
}

func TestAnalyzeObjectDiffsTableAlterSemantics(t *testing.T) {
	beforeDDL := `CREATE TABLE "public"."orders" (
  "id" BIGINT NOT NULL PRIMARY KEY,
  "customer_name" VARCHAR(255) NULL,
  "legacy_note" TEXT NULL,
  "status" VARCHAR(32) NULL
);`

	mockW := &worker.MockClient{
		TableDetailFn: func(_ context.Context, p worker.TableDetailParams) (worker.TableDetailResult, error) {
			if p.Table != "orders" {
				t.Fatalf("unexpected TableDetail target: %s", p.Table)
			}
			return worker.TableDetailResult{
				Exists: true,
				DDL:    beforeDDL,
			}, nil
		},
		DiagnoseSQLFn: func(_ context.Context, _ worker.DiagnoseSQLParams) (worker.DiagnoseSQLResult, error) {
			return worker.DiagnoseSQLResult{
				Diagnostics: []worker.SQLDiagnostic{
					{Severity: "warning", Line: 1, Column: 1, Message: "修改列类型在生产库可能触发锁表"},
				},
			}, nil
		},
	}

	svc, _, admin, asset := setupDiffTestService(t, mockW)
	alterSQL := `ALTER TABLE public.orders
  MODIFY COLUMN customer_name VARCHAR(64) NOT NULL,
  DROP COLUMN legacy_note,
  ADD COLUMN total_amount DECIMAL(18,2) NOT NULL;
CREATE INDEX idx_orders_status ON public.orders (status);`

	diffs, err := svc.AnalyzeObjectDiffs(context.Background(), admin.ID, asset, "app", "public", alterSQL, nil)
	if err != nil {
		t.Fatalf("AnalyzeObjectDiffs: %v", err)
	}
	if len(diffs) != 1 {
		t.Fatalf("expected 1 grouped table diff item, got %d (%+v)", len(diffs), diffs)
	}
	d := diffs[0]
	if d.ObjectKind != "table" || d.ObjectName != "orders" || !d.ExistedBefore || d.ChangeType != "alter" {
		t.Fatalf("unexpected diff metadata: %+v", d)
	}
	if !d.HasBreakingChange {
		t.Fatalf("expected HasBreakingChange=true for type narrowing + NULL->NOT NULL + DROP COLUMN")
	}
	if d.BeforeDDL == "" || d.AfterDDL == "" || !strings.Contains(d.AfterDDL, "total_amount") || strings.Contains(d.AfterDDL, "legacy_note") {
		t.Fatalf("expected projected AfterDDL to include total_amount and drop legacy_note, got:\n%s", d.AfterDDL)
	}
	if len(d.SyntaxDiagnostics) != 1 {
		t.Fatalf("expected 1 syntax diagnostic, got %d", len(d.SyntaxDiagnostics))
	}

	var sawDrop, sawNarrow, sawNotNull, sawAdd, sawIdx bool
	for _, sc := range d.SemanticChanges {
		switch {
		case sc.Category == "column" && sc.Action == "removed" && sc.Target == "legacy_note" && sc.Severity == "breaking":
			sawDrop = true
		case sc.Category == "column" && sc.Action == "modified" && sc.Target == "customer_name" && strings.Contains(sc.Summary, "数据类型") && sc.Severity == "breaking":
			sawNarrow = true
		case sc.Category == "column" && sc.Action == "modified" && sc.Target == "customer_name" && strings.Contains(sc.Summary, "NOT NULL") && sc.Severity == "breaking":
			sawNotNull = true
		case sc.Category == "column" && sc.Action == "added" && sc.Target == "total_amount" && sc.Severity == "warning":
			sawAdd = true
		case sc.Category == "index" && sc.Action == "added" && sc.Target == "idx_orders_status":
			sawIdx = true
		}
	}
	if !sawDrop || !sawNarrow || !sawNotNull || !sawAdd || !sawIdx {
		t.Fatalf("missing expected semantic changes: drop=%v narrow=%v notNull=%v add=%v idx=%v; got=%+v", sawDrop, sawNarrow, sawNotNull, sawAdd, sawIdx, d.SemanticChanges)
	}
}

func TestAnalyzeObjectDiffsViewCompare(t *testing.T) {
	oldView := `CREATE OR REPLACE VIEW public.v_active_orders AS
SELECT o.id, o.order_no, o.status
FROM public.orders o
WHERE o.status = 'PAID';`

	newView := `CREATE OR REPLACE VIEW public.v_active_orders AS
SELECT o.id, o.order_no, u.username AS buyer_name
FROM public.orders o
JOIN public.users u ON u.id = o.user_id
WHERE o.status IN ('PAID', 'SHIPPED');`

	mockW := &worker.MockClient{
		ObjectSourceFn: func(_ context.Context, p worker.ObjectSourceParams) (worker.ObjectSourceResult, error) {
			if p.Node.Kind != "view" {
				t.Fatalf("expected kind=view, got %s", p.Node.Kind)
			}
			return worker.ObjectSourceResult{Exists: true, Kind: "view", Name: p.Node.Name, Schema: p.Node.Schema, SQL: oldView}, nil
		},
	}
	svc, _, admin, asset := setupDiffTestService(t, mockW)
	diffs, err := svc.AnalyzeObjectDiffs(context.Background(), admin.ID, asset, "app", "public", newView, nil)
	if err != nil {
		t.Fatalf("AnalyzeObjectDiffs: %v", err)
	}
	if len(diffs) != 1 {
		t.Fatalf("expected 1 view diff, got %d", len(diffs))
	}
	d := diffs[0]
	if d.ObjectKind != "view" || !d.HasBreakingChange {
		t.Fatalf("expected breaking view diff (removed column status), got %+v", d)
	}
	var sawRemovedStatus, sawAddedBuyer, sawJoin, sawWhere bool
	for _, sc := range d.SemanticChanges {
		switch {
		case sc.Category == "projection" && sc.Action == "removed" && sc.Target == "status" && sc.Severity == "breaking":
			sawRemovedStatus = true
		case sc.Category == "projection" && sc.Action == "added" && sc.Target == "buyer_name":
			sawAddedBuyer = true
		case sc.Category == "dependency" && strings.Contains(sc.After, "public.users"):
			sawJoin = true
		case sc.Category == "statement" && sc.Target == "WHERE":
			sawWhere = true
		}
	}
	if !sawRemovedStatus || !sawAddedBuyer || !sawJoin || !sawWhere {
		t.Fatalf("missing view semantic items: removed=%v added=%v join=%v where=%v; got=%+v", sawRemovedStatus, sawAddedBuyer, sawJoin, sawWhere, d.SemanticChanges)
	}
}

func TestAnalyzeObjectDiffsFunctionAndProcedureBodies(t *testing.T) {
	oldFn := `CREATE OR REPLACE FUNCTION public.calc_fee(p_amount NUMERIC, p_rate NUMERIC DEFAULT 0.05)
RETURNS NUMERIC AS $$
BEGIN
  RETURN p_amount * p_rate;
END;
$$ LANGUAGE plpgsql;`

	newFn := `CREATE OR REPLACE FUNCTION public.calc_fee(p_amount BIGINT)
RETURNS INTEGER AS $$
BEGIN
  INSERT INTO public.fee_audit(amount) VALUES (p_amount);
  RETURN p_amount;
END;
$$ LANGUAGE plpgsql;`

	oldProc := `CREATE PROCEDURE sync_order_stats(IN p_days INT)
BEGIN
  SELECT COUNT(*) FROM orders;
END;`

	newProc := `CREATE OR REPLACE PROCEDURE sync_order_stats(IN p_days INT, IN p_force BOOLEAN DEFAULT FALSE)
BEGIN
  UPDATE orders SET synced = 1 WHERE days <= p_days;
  EXECUTE IMMEDIATE 'ANALYZE TABLE orders';
  COMMIT;
END;`

	mockW := &worker.MockClient{
		ObjectSourceFn: func(_ context.Context, p worker.ObjectSourceParams) (worker.ObjectSourceResult, error) {
			switch p.Node.Kind {
			case "function":
				return worker.ObjectSourceResult{Exists: true, Kind: "function", Name: p.Node.Name, SQL: oldFn}, nil
			case "procedure":
				return worker.ObjectSourceResult{Exists: true, Kind: "procedure", Name: p.Node.Name, SQL: oldProc}, nil
			default:
				return worker.ObjectSourceResult{Exists: false}, nil
			}
		},
	}

	svc, _, admin, asset := setupDiffTestService(t, mockW)
	combinedSQL := newFn + "\n" + newProc
	diffs, err := svc.AnalyzeObjectDiffs(context.Background(), admin.ID, asset, "app", "public", combinedSQL, nil)
	if err != nil {
		t.Fatalf("AnalyzeObjectDiffs: %v", err)
	}
	if len(diffs) != 2 {
		t.Fatalf("expected 2 diff items (function + procedure), got %d (%+v)", len(diffs), diffs)
	}

	fnDiff := diffs[0]
	if fnDiff.ObjectKind != "function" || !fnDiff.HasBreakingChange {
		t.Fatalf("expected breaking function diff, got %+v", fnDiff)
	}
	var sawParamMod, sawParamRem, sawRetMod, sawWriteAudit bool
	for _, sc := range fnDiff.SemanticChanges {
		switch {
		case sc.Category == "parameter" && sc.Action == "modified" && sc.Severity == "breaking":
			sawParamMod = true
		case sc.Category == "parameter" && sc.Action == "removed" && sc.Severity == "breaking":
			sawParamRem = true
		case sc.Category == "return_type" && sc.Severity == "breaking":
			sawRetMod = true
		case sc.Category == "dependency" && sc.Action == "added" && strings.EqualFold(sc.Target, "public.fee_audit"):
			sawWriteAudit = true
		}
	}
	if !sawParamMod || !sawParamRem || !sawRetMod || !sawWriteAudit {
		t.Fatalf("missing function semantics: pMod=%v pRem=%v ret=%v write=%v; got=%+v", sawParamMod, sawParamRem, sawRetMod, sawWriteAudit, fnDiff.SemanticChanges)
	}

	procDiff := diffs[1]
	if procDiff.ObjectKind != "procedure" {
		t.Fatalf("expected procedure diff, got %+v", procDiff)
	}
	var sawOptParam, sawWriteOrders, sawDyn, sawTx bool
	for _, sc := range procDiff.SemanticChanges {
		switch {
		case sc.Category == "parameter" && sc.Action == "added" && sc.Severity == "info":
			sawOptParam = true
		case sc.Category == "dependency" && strings.EqualFold(sc.Target, "orders"):
			sawWriteOrders = true
		case sc.Category == "statement" && sc.Target == "动态 SQL":
			sawDyn = true
		case sc.Category == "transaction":
			sawTx = true
		}
	}
	if !sawOptParam || !sawWriteOrders || !sawDyn || !sawTx {
		t.Fatalf("missing procedure semantics: optParam=%v write=%v dyn=%v tx=%v; got=%+v", sawOptParam, sawWriteOrders, sawDyn, sawTx, procDiff.SemanticChanges)
	}
}

func TestAnalyzeObjectDiffsCreateAndDrop(t *testing.T) {
	mockW := &worker.MockClient{
		ObjectSourceFn: func(_ context.Context, p worker.ObjectSourceParams) (worker.ObjectSourceResult, error) {
			if strings.EqualFold(p.Node.Name, "fn_old") {
				return worker.ObjectSourceResult{Exists: true, Kind: "function", Name: "fn_old", SQL: "CREATE FUNCTION fn_old() RETURNS INT BEGIN RETURN 1; END;"}, nil
			}
			return worker.ObjectSourceResult{Exists: false}, nil
		},
		TableDetailFn: func(_ context.Context, _ worker.TableDetailParams) (worker.TableDetailResult, error) {
			return worker.TableDetailResult{Exists: false}, nil
		},
	}

	svc, _, admin, asset := setupDiffTestService(t, mockW)
	sqlText := `CREATE TABLE public.brand_new (id BIGINT NOT NULL PRIMARY KEY, title VARCHAR(128));
DROP FUNCTION IF EXISTS public.fn_old;`
	diffs, err := svc.AnalyzeObjectDiffs(context.Background(), admin.ID, asset, "app", "public", sqlText, nil)
	if err != nil {
		t.Fatalf("AnalyzeObjectDiffs: %v", err)
	}
	if len(diffs) != 2 {
		t.Fatalf("expected 2 diff items, got %d", len(diffs))
	}
	if diffs[0].ObjectKind != "table" || diffs[0].ExistedBefore || diffs[0].ChangeType != "create" {
		t.Fatalf("unexpected create table diff: %+v", diffs[0])
	}
	if diffs[1].ObjectKind != "function" || !diffs[1].ExistedBefore || diffs[1].ChangeType != "drop" || !diffs[1].HasBreakingChange {
		t.Fatalf("unexpected drop function diff: %+v", diffs[1])
	}
}

func TestAnalyzeObjectDiffsDamengAndFetchErrors(t *testing.T) {
	ctx := context.Background()
	st, err := db.Open(ctx, "sqlite", filepath.Join(t.TempDir(), "dm_diff.db"))
	if err != nil {
		t.Fatalf("Open: %v", err)
	}
	defer st.Close()

	vault, _ := crypto.NewVault(make([]byte, 32))
	sec, _ := vault.EncryptJSON(crypto.SecretBlob{Password: "pw"})
	admin, _ := st.BootstrapSuperAdmin(ctx, "admin", "Admin", "", "h")
	proj, _ := st.CreateProject(ctx, db.Project{ProjCode: "core", ProjName: "Core"}, nil)
	dmAsset, _ := st.CreateAsset(ctx, db.Asset{
		ProjectID: proj.ID, AssetName: "skylerx-dm8", AssetKind: "database", DriverKey: "dameng",
		EnvTier: "prod", Host: "127.0.0.1", Port: 5236, DBName: "DAMENG", Username: "SYSDBA", SecretBlob: sec, ReadOnly: false,
	})

	oldViewSQL := `CREATE OR REPLACE VIEW "testaaa"."v_customer_orders" AS
SELECT c.customer_id, c.full_name
FROM testaaa.customers c;`

	newViewSQL := `CREATE OR REPLACE VIEW "testaaa"."v_customer_orders" AS
SELECT c.customer_id, c.full_name, c.city
FROM testaaa.customers c;`

	// 1. Live ObjectSource succeeds on Dameng asset (EffectiveReadOnly must be false).
	liveMock := &worker.MockClient{
		ObjectSourceFn: func(_ context.Context, p worker.ObjectSourceParams) (worker.ObjectSourceResult, error) {
			if worker.EffectiveReadOnly(p.Profile.Driver, p.Profile.ReadOnly) {
				t.Fatalf("Dameng EffectiveReadOnly must be false so Bridge.java does not reject session")
			}
			if p.Profile.ReadOnly {
				t.Fatalf("writable Dameng asset should keep Profile.ReadOnly=false")
			}
			return worker.ObjectSourceResult{
				Exists: true,
				Kind:   "view",
				Name:   p.Node.Name,
				Schema: p.Node.Schema,
				SQL:    oldViewSQL,
			}, nil
		},
	}
	svcLive := NewService(st, vault, liveMock, audit.NewService(st))
	liveDiffs, err := svcLive.AnalyzeObjectDiffs(ctx, admin.ID, dmAsset, "DAMENG", "testaaa", newViewSQL, []ObjectDiffItem{
		{
			ObjectKind:    "view",
			Schema:        "testaaa",
			ObjectName:    "v_customer_orders",
			NodeKey:       "dm-node-view-1",
			ExistedBefore: true,
		},
	})
	if err != nil {
		t.Fatalf("live AnalyzeObjectDiffs: %v", err)
	}
	if len(liveDiffs) != 1 || !liveDiffs[0].ExistedBefore || liveDiffs[0].ChangeType != "replace" || strings.TrimSpace(liveDiffs[0].BeforeDDL) == "" {
		t.Fatalf("expected live Dameng view diff with ExistedBefore=true and non-empty BeforeDDL, got %+v", liveDiffs)
	}
	if liveDiffs[0].NodeKey != "dm-node-view-1" {
		t.Fatalf("expected NodeKey preserved, got %q", liveDiffs[0].NodeKey)
	}
	var sawCityAdded bool
	for _, sc := range liveDiffs[0].SemanticChanges {
		if sc.Category == "projection" && sc.Action == "added" && strings.EqualFold(sc.Target, "city") {
			sawCityAdded = true
		}
	}
	if !sawCityAdded {
		t.Fatalf("expected semantic diff to detect added view column city, got %+v", liveDiffs[0].SemanticChanges)
	}

	// 2. When live ObjectSource errors, MUST fail loudly instead of falling back to clientHints.
	errMock := &worker.MockClient{
		ObjectSourceFn: func(_ context.Context, _ worker.ObjectSourceParams) (worker.ObjectSourceResult, error) {
			return worker.ObjectSourceResult{}, errors.New("mock rpc timeout")
		},
	}
	svcErr := NewService(st, vault, errMock, audit.NewService(st))
	_, err = svcErr.AnalyzeObjectDiffs(ctx, admin.ID, dmAsset, "DAMENG", "", newViewSQL, []ObjectDiffItem{
		{
			ObjectKind:    "view",
			Schema:        "",
			ObjectName:    "v_customer_orders",
			ChangeType:    "replace",
			ExistedBefore: true,
			BeforeDDL:     oldViewSQL,
			AfterDDL:      newViewSQL,
		},
	})
	if err == nil || !strings.Contains(err.Error(), "v_customer_orders") || !strings.Contains(err.Error(), "mock rpc timeout") {
		t.Fatalf("expected error mentioning object and root cause on ObjectSource RPC failure, got: %v", err)
	}

	// 3. When live ObjectSource says Exists=true but SQL is empty, MUST fail loudly.
	emptySQLMock := &worker.MockClient{
		ObjectSourceFn: func(_ context.Context, p worker.ObjectSourceParams) (worker.ObjectSourceResult, error) {
			return worker.ObjectSourceResult{Exists: true, Kind: "view", Name: p.Node.Name, SQL: "   "}, nil
		},
	}
	svcEmptySQL := NewService(st, vault, emptySQLMock, audit.NewService(st))
	if _, err = svcEmptySQL.AnalyzeObjectDiffs(ctx, admin.ID, dmAsset, "DAMENG", "testaaa", newViewSQL, nil); err == nil {
		t.Fatalf("expected error when ObjectSource returns Exists=true with empty SQL")
	}

	// 4. When caller edits an existing object (hint.ExistedBefore=true / BeforeDDL) but target DB reports Exists=false, MUST fail loudly.
	notFoundMock := &worker.MockClient{
		ObjectSourceFn: func(_ context.Context, _ worker.ObjectSourceParams) (worker.ObjectSourceResult, error) {
			return worker.ObjectSourceResult{Exists: false}, nil
		},
		TableDetailFn: func(_ context.Context, _ worker.TableDetailParams) (worker.TableDetailResult, error) {
			return worker.TableDetailResult{Exists: false}, nil
		},
	}
	svcNotFound := NewService(st, vault, notFoundMock, audit.NewService(st))
	if _, err = svcNotFound.AnalyzeObjectDiffs(ctx, admin.ID, dmAsset, "DAMENG", "testaaa", newViewSQL, []ObjectDiffItem{
		{ObjectKind: "view", Schema: "testaaa", ObjectName: "v_customer_orders", ExistedBefore: true, BeforeDDL: oldViewSQL},
	}); err == nil {
		t.Fatalf("expected error when editing existing view that could not be found in target DB")
	}

	// 5. Truly brand-new CREATE VIEW (Exists=false and no existing hint) succeeds as create.
	brandNewDiffs, err := svcNotFound.AnalyzeObjectDiffs(ctx, admin.ID, dmAsset, "DAMENG", "testaaa", newViewSQL, nil)
	if err != nil {
		t.Fatalf("expected brand-new view create to succeed, got: %v", err)
	}
	if len(brandNewDiffs) != 1 || brandNewDiffs[0].ExistedBefore || brandNewDiffs[0].ChangeType != "create" {
		t.Fatalf("expected ExistedBefore=false and ChangeType=create for brand-new view, got: %+v", brandNewDiffs)
	}

	// 6. ALTER TABLE fails if TableDetail RPC errors or reports Exists=false.
	alterSQL := `ALTER TABLE "testaaa"."customers" ADD COLUMN "note" VARCHAR(64);`
	if _, err = svcNotFound.AnalyzeObjectDiffs(ctx, admin.ID, dmAsset, "DAMENG", "testaaa", alterSQL, nil); err == nil {
		t.Fatalf("expected error when ALTER TABLE target does not exist in target DB")
	}
	errTableMock := &worker.MockClient{
		TableDetailFn: func(_ context.Context, _ worker.TableDetailParams) (worker.TableDetailResult, error) {
			return worker.TableDetailResult{}, errors.New("jdbc detail failed")
		},
	}
	svcErrTable := NewService(st, vault, errTableMock, audit.NewService(st))
	if _, err = svcErrTable.AnalyzeObjectDiffs(ctx, admin.ID, dmAsset, "DAMENG", "testaaa", alterSQL, nil); err == nil || !strings.Contains(err.Error(), "jdbc detail failed") {
		t.Fatalf("expected error on TableDetail RPC failure, got: %v", err)
	}
}
