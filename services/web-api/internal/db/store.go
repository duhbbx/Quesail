package db

import (
	"context"
	"database/sql"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"time"

	_ "github.com/go-sql-driver/mysql"
	_ "github.com/jackc/pgx/v5/stdlib"
	_ "github.com/sijms/go-ora/v2"
	_ "modernc.org/sqlite"
)

const (
	migrationV1ID = "0001_initial_v1"
	migrationV2ID = "0002_workbench_ext_v2"
	migrationV3ID = "0003_platform_suite_v3"
	migrationV4ID = "0004_asset_privacy_v4"
	migrationV5ID = "0005_user_db_grants_v5"
	migrationV6ID = "0006_enterprise_gov_v6"
	migrationV7ID = "0007_platform_phases2_to_5_v7"
	migrationV8ID = "0008_d_phase1_security_observability_v8"
	migrationV9ID  = "0009_gov_and_d_phase2_v9"
	migrationV10ID = "0010_suite_and_d_phase3_v10"
)

// Store encapsulates the metadata database connection pool, dialect, and SQLite write lock.
type Store struct {
	sqlDB   *sql.DB
	dialect Dialect
	writeMu sync.Mutex // serializes writes for SQLite to eliminate SQLITE_BUSY
}

// Open connects to the configured metadata database engine, applies WAL/timeout pragmas on SQLite,
// runs idempotent schema migrations, and inserts default seed rows.
func Open(ctx context.Context, driverName, dsn string) (*Store, error) {
	dialect, err := ParseDialect(driverName)
	if err != nil {
		return nil, err
	}

	var driver string
	var openDSN string
	switch dialect {
	case DialectSQLite:
		driver = "sqlite"
		openDSN = prepareSQLiteDSN(dsn)
	case DialectMySQL:
		driver = "mysql"
		openDSN = dsn
	case DialectPostgreSQL:
		driver = "pgx"
		openDSN = dsn
	case DialectOracle:
		driver = "oracle"
		openDSN = dsn
	}

	sqldb, err := sql.Open(driver, openDSN)
	if err != nil {
		return nil, fmt.Errorf("open %s metadata store: %w", dialect, err)
	}

	if dialect == DialectSQLite {
		// Single connection guarantees zero SQLITE_BUSY under concurrent goroutines.
		sqldb.SetMaxOpenConns(1)
		sqldb.SetMaxIdleConns(1)
	} else {
		sqldb.SetMaxOpenConns(25)
		sqldb.SetMaxIdleConns(5)
		sqldb.SetConnMaxLifetime(30 * time.Minute)
	}

	if err := sqldb.PingContext(ctx); err != nil {
		_ = sqldb.Close()
		return nil, fmt.Errorf("ping %s metadata store: %w", dialect, err)
	}

	st := &Store{sqlDB: sqldb, dialect: dialect}
	if dialect == DialectSQLite {
		if _, err := sqldb.ExecContext(ctx, "PRAGMA journal_mode=WAL;"); err != nil {
			_ = sqldb.Close()
			return nil, fmt.Errorf("sqlite enable WAL: %w", err)
		}
		if _, err := sqldb.ExecContext(ctx, "PRAGMA busy_timeout=5000;"); err != nil {
			_ = sqldb.Close()
			return nil, fmt.Errorf("sqlite set busy_timeout: %w", err)
		}
		if _, err := sqldb.ExecContext(ctx, "PRAGMA foreign_keys=ON;"); err != nil {
			_ = sqldb.Close()
			return nil, fmt.Errorf("sqlite enable foreign_keys: %w", err)
		}
	}

	if err := st.Migrate(ctx); err != nil {
		_ = sqldb.Close()
		return nil, fmt.Errorf("migrate %s metadata store: %w", dialect, err)
	}
	if err := st.SeedDefaults(ctx); err != nil {
		_ = sqldb.Close()
		return nil, fmt.Errorf("seed %s metadata store: %w", dialect, err)
	}
	return st, nil
}

func prepareSQLiteDSN(dsn string) string {
	if dsn == "" {
		dsn = "./data/quesail.db"
	}
	if dsn != ":memory:" && !strings.HasPrefix(dsn, "file:") {
		dir := filepath.Dir(dsn)
		if dir != "." && dir != "" {
			_ = os.MkdirAll(dir, 0o755)
		}
	}
	sep := "?"
	if strings.Contains(dsn, "?") {
		sep = "&"
	}
	if !strings.Contains(dsn, "busy_timeout") {
		dsn += sep + "_pragma=busy_timeout(5000)&_pragma=journal_mode(WAL)"
	}
	return dsn
}

// Close closes the underlying database pool.
func (s *Store) Close() error {
	if s == nil || s.sqlDB == nil {
		return nil
	}
	return s.sqlDB.Close()
}

// Dialect returns the active database dialect.
func (s *Store) Dialect() Dialect {
	return s.dialect
}

// Ping verifies database connectivity.
func (s *Store) Ping(ctx context.Context) error {
	return s.sqlDB.PingContext(ctx)
}

func (s *Store) execWrite(ctx context.Context, query string, args ...any) (sql.Result, error) {
	if s.dialect == DialectSQLite {
		s.writeMu.Lock()
		defer s.writeMu.Unlock()
	}
	return s.sqlDB.ExecContext(ctx, s.dialect.Rebind(query), args...)
}

func (s *Store) withWriteTx(ctx context.Context, fn func(*sql.Tx) error) error {
	if s.dialect == DialectSQLite {
		s.writeMu.Lock()
		defer s.writeMu.Unlock()
	}
	tx, err := s.sqlDB.BeginTx(ctx, nil)
	if err != nil {
		return err
	}
	if err := fn(tx); err != nil {
		_ = tx.Rollback()
		return err
	}
	return tx.Commit()
}

func (s *Store) queryRow(ctx context.Context, query string, args ...any) *sql.Row {
	return s.sqlDB.QueryRowContext(ctx, s.dialect.Rebind(query), args...)
}

func (s *Store) queryRows(ctx context.Context, query string, args ...any) (*sql.Rows, error) {
	return s.sqlDB.QueryContext(ctx, s.dialect.Rebind(query), args...)
}

// Migrate idempotently creates all core tables and secondary indexes, recording schema_migrations.
func (s *Store) Migrate(ctx context.Context) error {
	tables := CoreTables()
	// Ensure schema_migrations exists first.
	if err := s.ensureTable(ctx, tables[0]); err != nil {
		return err
	}

	var count int
	err := s.queryRow(ctx, "SELECT COUNT(*) FROM schema_migrations WHERE version_id = ?", migrationV1ID).Scan(&count)
	if err != nil {
		return fmt.Errorf("check migration %s: %w", migrationV1ID, err)
	}
	ensured := false
	ensureAll := func() error {
		if ensured {
			return nil
		}
		for _, tbl := range tables[1:] {
			if err := s.ensureTable(ctx, tbl); err != nil {
				return fmt.Errorf("ensure table %s: %w", tbl.Name, err)
			}
		}
		if err := s.ensureAuditHashColumns(ctx); err != nil {
			return fmt.Errorf("ensure audit hash columns: %w", err)
		}
		for _, idx := range CoreIndexes() {
			if err := s.ensureIndex(ctx, idx); err != nil {
				return fmt.Errorf("ensure index %s: %w", idx.Name, err)
			}
		}
		ensured = true
		return nil
	}

	if count == 0 {
		if err := ensureAll(); err != nil {
			return err
		}
		if _, err = s.execWrite(ctx, "INSERT INTO schema_migrations (version_id, applied_ms) VALUES (?, ?)", migrationV1ID, time.Now().UnixMilli()); err != nil {
			return err
		}
	}

	for _, verID := range []string{migrationV2ID, migrationV3ID, migrationV4ID, migrationV5ID, migrationV6ID, migrationV7ID, migrationV8ID, migrationV9ID, migrationV10ID} {
		var countV int
		if err := s.queryRow(ctx, "SELECT COUNT(*) FROM schema_migrations WHERE version_id = ?", verID).Scan(&countV); err != nil {
			return fmt.Errorf("check migration %s: %w", verID, err)
		}
		if countV == 0 {
			if err := ensureAll(); err != nil {
				return err
			}
			if _, err = s.execWrite(ctx, "INSERT INTO schema_migrations (version_id, applied_ms) VALUES (?, ?)", verID, time.Now().UnixMilli()); err != nil {
				return err
			}
		}
	}
	if err := ensureAll(); err != nil {
		return err
	}
	if err := s.migrateEnterpriseNext(ctx); err != nil {
		return err
	}
	if err := s.migrateAIMCP(ctx); err != nil {
		return err
	}
	if err := s.migrateAIMCPP1(ctx); err != nil {
		return err
	}
	return s.migrateAIMCPP2(ctx)
}

func (s *Store) ensureTable(ctx context.Context, tbl TableSpec) error {
	if s.dialect == DialectOracle {
		var exists int
		if err := s.queryRow(ctx, "SELECT COUNT(*) FROM user_tables WHERE table_name = UPPER(?)", tbl.Name).Scan(&exists); err != nil {
			return err
		}
		if exists > 0 {
			return nil
		}
	}
	ddl := BuildCreateTableDDL(s.dialect, tbl, true)
	_, err := s.execWrite(ctx, ddl)
	return err
}

func (s *Store) ensureAuditHashColumns(ctx context.Context) error {
	cols := []ColumnSpec{
		{Name: "chain_seq", Type: "BIGINT"},
		{Name: "prev_hash", Type: "VARCHAR(64)"},
		{Name: "row_hash", Type: "VARCHAR(64)"},
	}
	existing := map[string]bool{}
	switch s.dialect {
	case DialectSQLite:
		rows, err := s.queryRows(ctx, "PRAGMA table_info(audit_log)")
		if err != nil {
			return err
		}
		for rows.Next() {
			var cid int
			var name, colType string
			var notNull, pk int
			var dflt sql.NullString
			if err := rows.Scan(&cid, &name, &colType, &notNull, &dflt, &pk); err == nil {
				existing[strings.ToLower(name)] = true
			}
		}
		_ = rows.Close()
	case DialectPostgreSQL:
		rows, err := s.queryRows(ctx, "SELECT column_name FROM information_schema.columns WHERE table_schema = current_schema() AND table_name = 'audit_log'")
		if err != nil {
			return err
		}
		for rows.Next() {
			var name string
			if err := rows.Scan(&name); err == nil {
				existing[strings.ToLower(name)] = true
			}
		}
		_ = rows.Close()
	case DialectMySQL:
		rows, err := s.queryRows(ctx, "SELECT column_name FROM information_schema.columns WHERE table_schema = DATABASE() AND table_name = 'audit_log'")
		if err != nil {
			return err
		}
		for rows.Next() {
			var name string
			if err := rows.Scan(&name); err == nil {
				existing[strings.ToLower(name)] = true
			}
		}
		_ = rows.Close()
	case DialectOracle:
		rows, err := s.queryRows(ctx, "SELECT column_name FROM user_tab_columns WHERE table_name = 'AUDIT_LOG'")
		if err != nil {
			return err
		}
		for rows.Next() {
			var name string
			if err := rows.Scan(&name); err == nil {
				existing[strings.ToLower(name)] = true
			}
		}
		_ = rows.Close()
	}
	for _, col := range cols {
		if existing[strings.ToLower(col.Name)] {
			continue
		}
		alterSQL := fmt.Sprintf("ALTER TABLE audit_log ADD COLUMN %s %s", col.Name, s.dialect.MapType(col.Type))
		if s.dialect == DialectOracle {
			alterSQL = fmt.Sprintf("ALTER TABLE audit_log ADD (%s %s)", col.Name, s.dialect.MapType(col.Type))
		}
		if _, err := s.execWrite(ctx, alterSQL); err != nil {
			return err
		}
	}
	return nil
}

func (s *Store) ensureIndex(ctx context.Context, idx IndexSpec) error {
	switch s.dialect {
	case DialectOracle:
		var exists int
		if err := s.queryRow(ctx, "SELECT COUNT(*) FROM user_indexes WHERE index_name = UPPER(?)", idx.Name).Scan(&exists); err != nil {
			return err
		}
		if exists > 0 {
			return nil
		}
	case DialectMySQL:
		var exists int
		if err := s.queryRow(ctx,
			"SELECT COUNT(*) FROM information_schema.statistics WHERE table_schema = DATABASE() AND table_name = ? AND index_name = ?",
			idx.Table, idx.Name,
		).Scan(&exists); err != nil {
			return err
		}
		if exists > 0 {
			return nil
		}
	}
	ddl := BuildCreateIndexDDL(s.dialect, idx, true)
	_, err := s.execWrite(ctx, ddl)
	return err
}

// ErrNotFound is returned when a requested entity does not exist.
var ErrNotFound = errors.New("record not found")

// ErrConflict is returned on unique constraint or state conflicts.
var ErrConflict = errors.New("record conflict")
