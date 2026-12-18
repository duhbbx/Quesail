package db

import (
	"context"
	"encoding/json"
	"errors"
	"path/filepath"
	"regexp"
	"strings"
	"sync"
	"testing"
)

func TestFourEngineSchemaPortabilityAndRebind(t *testing.T) {
	identRe := regexp.MustCompile(`^[a-z][a-z0-9_]*$`)
	reserved := map[string]bool{
		"user": true, "order": true, "comment": true, "level": true, "size": true,
		"mode": true, "date": true, "type": true, "status": true, "key": true,
		"value": true, "group": true, "table": true, "index": true, "check": true,
		"default": true, "select": true, "where": true, "from": true, "join": true,
		"number": true, "varchar": true, "varchar2": true, "clob": true, "text": true,
	}

	for _, tbl := range CoreTables() {
		if len(tbl.Name) > 30 || !identRe.MatchString(tbl.Name) {
			t.Fatalf("invalid table identifier %q", tbl.Name)
		}
		if reserved[tbl.Name] {
			t.Fatalf("table %q is a reserved SQL keyword", tbl.Name)
		}
		for _, col := range tbl.Columns {
			if len(col.Name) > 30 || !identRe.MatchString(col.Name) {
				t.Fatalf("invalid column identifier %s.%s", tbl.Name, col.Name)
			}
			if reserved[col.Name] {
				t.Fatalf("column %s.%s is a reserved SQL keyword", tbl.Name, col.Name)
			}
		}
	}
	for _, idx := range CoreIndexes() {
		if len(idx.Name) > 30 || !identRe.MatchString(idx.Name) {
			t.Fatalf("invalid index identifier %q", idx.Name)
		}
		if reserved[idx.Name] {
			t.Fatalf("index %q is a reserved SQL keyword", idx.Name)
		}
	}

	// Verify DDL generation across all 4 engines.
	ticketTbl := CoreTables()[11] // sql_ticket
	mysqlDDL := BuildCreateTableDDL(DialectMySQL, ticketTbl, true)
	if !strings.Contains(mysqlDDL, "LONGTEXT") || !strings.Contains(mysqlDDL, "ENGINE=InnoDB") || !strings.Contains(mysqlDDL, "utf8mb4") {
		t.Fatalf("unexpected MySQL DDL:\n%s", mysqlDDL)
	}
	pgDDL := BuildCreateTableDDL(DialectPostgreSQL, ticketTbl, true)
	if !strings.Contains(pgDDL, "CREATE TABLE IF NOT EXISTS") || !strings.Contains(pgDDL, "TEXT") || !strings.Contains(pgDDL, "BIGINT") {
		t.Fatalf("unexpected PostgreSQL DDL:\n%s", pgDDL)
	}
	oraDDL := BuildCreateTableDDL(DialectOracle, ticketTbl, true)
	if strings.Contains(oraDDL, "IF NOT EXISTS") || !strings.Contains(oraDDL, "VARCHAR2(36)") || !strings.Contains(oraDDL, "NUMBER(19)") || !strings.Contains(oraDDL, "CLOB") {
		t.Fatalf("unexpected Oracle DDL:\n%s", oraDDL)
	}
	sqliteDDL := BuildCreateTableDDL(DialectSQLite, ticketTbl, true)
	if !strings.Contains(sqliteDDL, "CREATE TABLE IF NOT EXISTS") || !strings.Contains(sqliteDDL, "TEXT") {
		t.Fatalf("unexpected SQLite DDL:\n%s", sqliteDDL)
	}

	// Verify index DDL does not emit invalid IF NOT EXISTS on MySQL/Oracle.
	idx := CoreIndexes()[0]
	if strings.Contains(BuildCreateIndexDDL(DialectMySQL, idx, true), "IF NOT EXISTS") {
		t.Fatalf("MySQL does not support CREATE INDEX IF NOT EXISTS")
	}
	if strings.Contains(BuildCreateIndexDDL(DialectOracle, idx, true), "IF NOT EXISTS") {
		t.Fatalf("Oracle 19c does not support CREATE INDEX IF NOT EXISTS")
	}

	// Verify Rebind preserves '?' inside string literals.
	rawQ := "SELECT * FROM sys_user WHERE username = ? AND email = '?' AND is_active = ?"
	if got := DialectPostgreSQL.Rebind(rawQ); got != "SELECT * FROM sys_user WHERE username = $1 AND email = '?' AND is_active = $2" {
		t.Fatalf("unexpected PG rebind: %s", got)
	}
	if got := DialectOracle.Rebind(rawQ); got != "SELECT * FROM sys_user WHERE username = :1 AND email = '?' AND is_active = :2" {
		t.Fatalf("unexpected Oracle rebind: %s", got)
	}
	if got := DialectOracle.paginateSQL(20, 40); got != " OFFSET 40 ROWS FETCH NEXT 20 ROWS ONLY" {
		t.Fatalf("unexpected Oracle pagination: %s", got)
	}
}

func TestSQLiteStoreEndToEndAndConcurrency(t *testing.T) {
	ctx := context.Background()
	dbPath := filepath.Join(t.TempDir(), "test.db")
	st, err := Open(ctx, "sqlite", dbPath)
	if err != nil {
		t.Fatalf("Open sqlite: %v", err)
	}
	defer st.Close()

	// Verify WAL mode and busy_timeout.
	var jm string
	if err := st.queryRow(ctx, "PRAGMA journal_mode;").Scan(&jm); err != nil {
		t.Fatalf("PRAGMA journal_mode: %v", err)
	}
	if strings.ToLower(jm) != "wal" {
		t.Fatalf("expected wal journal_mode, got %q", jm)
	}
	var bt int
	if err := st.queryRow(ctx, "PRAGMA busy_timeout;").Scan(&bt); err != nil {
		t.Fatalf("PRAGMA busy_timeout: %v", err)
	}
	if bt != 5000 {
		t.Fatalf("expected busy_timeout=5000, got %d", bt)
	}

	// Idempotent re-migration.
	if err := st.Migrate(ctx); err != nil {
		t.Fatalf("idempotent Migrate: %v", err)
	}

	// Check seeded roles, env policies, ssh rules.
	roles, err := st.ListRoles(ctx)
	if err != nil || len(roles) != 5 {
		t.Fatalf("expected 5 built-in roles, got %d (err=%v)", len(roles), err)
	}
	policies, err := st.ListEnvPolicies(ctx)
	if err != nil || len(policies) != 3 {
		t.Fatalf("expected 3 env policies, got %d (err=%v)", len(policies), err)
	}
	rules, err := st.ListSSHCmdRules(ctx)
	if err != nil || len(rules) < 5 {
		t.Fatalf("expected >=5 seeded ssh_cmd_rule rows, got %d (err=%v)", len(rules), err)
	}

	// Bootstrap superadmin (only allowed once).
	admin, err := st.BootstrapSuperAdmin(ctx, "admin", "System Admin", "admin@quesail.local", "hash1")
	if err != nil {
		t.Fatalf("BootstrapSuperAdmin: %v", err)
	}
	if _, err := st.BootstrapSuperAdmin(ctx, "admin2", "Second", "", "hash2"); !errors.Is(err, ErrConflict) {
		t.Fatalf("expected ErrConflict on second bootstrap, got %v", err)
	}

	// Project + Asset + Workflow + Ticket.
	proj, err := st.CreateProject(ctx, Project{ProjCode: "core", ProjName: "Core Platform"}, []ProjectMember{
		{UserID: admin.ID, IsOwner: true},
	})
	if err != nil {
		t.Fatalf("CreateProject: %v", err)
	}
	asset, err := st.CreateAsset(ctx, Asset{
		ProjectID: proj.ID, AssetName: "prod-pg", AssetKind: "database",
		DriverKey: "postgresql", EnvTier: "prod", Host: "10.0.0.10", Port: 5432,
		DBName: "app_prod", Username: "app", SecretBlob: "v1:abc:def", ReadOnly: true, RecEnabled: -1,
	})
	if err != nil {
		t.Fatalf("CreateAsset: %v", err)
	}

	tpl, _, err := st.SaveWorkflowDraft(ctx, WorkflowTemplate{TplName: "Prod Approval", IsEnabled: true}, json.RawMessage(`{"nodes":[],"edges":[]}`), admin.ID)
	if err != nil {
		t.Fatalf("SaveWorkflowDraft: %v", err)
	}
	ver, err := st.PublishWorkflowVersion(ctx, tpl.ID, json.RawMessage(`{"nodes":[{"id":"n1","type":"start"}],"edges":[]}`), admin.ID)
	if err != nil || ver.VerNum != 1 {
		t.Fatalf("PublishWorkflowVersion: ver=%+v err=%v", ver, err)
	}

	tkt, err := st.CreateTicket(ctx, Ticket{
		TicketKind: "sql_change", ProjectID: proj.ID, AssetID: asset.ID, EnvTier: "prod",
		ApplicantID: admin.ID, WorkflowVerID: ver.ID, CurNodeID: "n1", TicketState: "pending",
		RiskLevel: "high", Title: "Add index", PayloadJSON: json.RawMessage(`{"sql":"CREATE INDEX idx_x ON t(a);"}`),
	})
	if err != nil {
		t.Fatalf("CreateTicket: %v", err)
	}
	loadedTkt, err := st.GetTicketByID(ctx, tkt.ID)
	if err != nil || loadedTkt.Title != "Add index" {
		t.Fatalf("GetTicketByID: %+v err=%v", loadedTkt, err)
	}

	// Concurrent SQLite write stress test (16 goroutines x 5 writes = 80 concurrent writes).
	var wg sync.WaitGroup
	errCh := make(chan error, 80)
	for g := 0; g < 16; g++ {
		wg.Add(1)
		go func(gid int) {
			defer wg.Done()
			for i := 0; i < 5; i++ {
				_, err := st.AppendAuditLog(ctx, AuditLog{
					UserID: admin.ID, Username: admin.Username, AssetID: asset.ID, EnvTier: "prod",
					OpKind: "query", OpAction: "execute", RiskLevel: "low", ClientIP: "127.0.0.1",
					DetailJSON: json.RawMessage(`{"ok":true}`),
				})
				if err != nil {
					errCh <- err
				}
			}
		}(g)
	}
	wg.Wait()
	close(errCh)
	for err := range errCh {
		t.Fatalf("concurrent SQLite write failed: %v", err)
	}
	logs, err := st.ListAuditLogs(ctx, AuditFilter{Limit: 100})
	if err != nil || len(logs) != 80 {
		t.Fatalf("expected 80 audit logs, got %d (err=%v)", len(logs), err)
	}
	chainRep, err := st.VerifyAuditChain(ctx, 1000)
	if err != nil || !chainRep.Valid || chainRep.CheckedRows != 80 || chainRep.FirstSeq != 1 || chainRep.LastSeq != 80 {
		t.Fatalf("expected valid 80-row audit chain, got %+v (err=%v)", chainRep, err)
	}
	if _, err := st.execWrite(ctx, `UPDATE audit_log SET detail_json = '{"tampered":true}' WHERE chain_seq = 10`); err != nil {
		t.Fatalf("tamper audit_log: %v", err)
	}
	tamperedRep, err := st.VerifyAuditChain(ctx, 1000)
	if err != nil {
		t.Fatalf("VerifyAuditChain after tamper: %v", err)
	}
	if tamperedRep.Valid || len(tamperedRep.BrokenEntries) != 1 || tamperedRep.BrokenEntries[0].ChainSeq != 10 || tamperedRep.BrokenEntries[0].Reason != "row_hash_tampered" {
		t.Fatalf("expected row_hash_tampered at chainSeq=10, got %+v", tamperedRep)
	}
}

func TestMigrateUpgradesExistingV6Database(t *testing.T) {
	ctx := context.Background()
	dbPath := filepath.Join(t.TempDir(), "upgrade.db")
	st, err := Open(ctx, "sqlite", dbPath)
	if err != nil {
		t.Fatalf("Open sqlite: %v", err)
	}
	defer st.Close()

	phaseTables := []string{
		"ticket_dml_snapshot",
		"release_pipeline",
		"schema_drift_check",
		"data_archive_job",
		"data_access_policy",
		"sys_dist_lock",
	}
	for _, tbl := range phaseTables {
		if _, err := st.execWrite(ctx, "DROP TABLE "+tbl); err != nil {
			t.Fatalf("drop %s: %v", tbl, err)
		}
	}
	if _, err := st.execWrite(ctx, "DELETE FROM schema_migrations WHERE version_id = ?", migrationV7ID); err != nil {
		t.Fatalf("delete migration %s: %v", migrationV7ID, err)
	}

	if err := st.Migrate(ctx); err != nil {
		t.Fatalf("Migrate v6->v7: %v", err)
	}

	for _, tbl := range phaseTables {
		var found int
		if err := st.queryRow(ctx, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'table' AND name = ?", tbl).Scan(&found); err != nil {
			t.Fatalf("query sqlite_master %s: %v", tbl, err)
		}
		if found != 1 {
			t.Fatalf("expected table %s to be recreated after v7 migration", tbl)
		}
	}
	var migCount int
	if err := st.queryRow(ctx, "SELECT COUNT(*) FROM schema_migrations WHERE version_id = ?", migrationV7ID).Scan(&migCount); err != nil || migCount != 1 {
		t.Fatalf("expected migration %s recorded, got count=%d err=%v", migrationV7ID, migCount, err)
	}
	if _, err := st.ListSchemaDriftChecks(ctx); err != nil {
		t.Fatalf("ListSchemaDriftChecks after upgrade: %v", err)
	}
	if _, err := st.ListReleasePipelines(ctx, 10); err != nil {
		t.Fatalf("ListReleasePipelines after upgrade: %v", err)
	}
	if _, err := st.ListDataArchiveJobs(ctx); err != nil {
		t.Fatalf("ListDataArchiveJobs after upgrade: %v", err)
	}
	if _, err := st.ListDataAccessPolicies(ctx); err != nil {
		t.Fatalf("ListDataAccessPolicies after upgrade: %v", err)
	}

	// Defensive fallback: missing table should be ensured even when all migration IDs are already present.
	if _, err := st.execWrite(ctx, "DROP TABLE schema_drift_check"); err != nil {
		t.Fatalf("drop schema_drift_check: %v", err)
	}
	if err := st.Migrate(ctx); err != nil {
		t.Fatalf("Migrate defensive pass: %v", err)
	}
	if _, err := st.ListSchemaDriftChecks(ctx); err != nil {
		t.Fatalf("ListSchemaDriftChecks after defensive ensure: %v", err)
	}
}
