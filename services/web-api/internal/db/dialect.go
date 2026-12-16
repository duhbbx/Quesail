package db

import (
	"fmt"
	"strings"
)

// Dialect identifies the target metadata database engine.
type Dialect string

const (
	DialectSQLite     Dialect = "sqlite"
	DialectMySQL      Dialect = "mysql"
	DialectPostgreSQL Dialect = "postgres"
	DialectOracle     Dialect = "oracle"
)

// ParseDialect normalizes a driver name string into a Dialect.
func ParseDialect(name string) (Dialect, error) {
	switch strings.ToLower(strings.TrimSpace(name)) {
	case "sqlite", "sqlite3":
		return DialectSQLite, nil
	case "mysql":
		return DialectMySQL, nil
	case "postgres", "postgresql", "pgx":
		return DialectPostgreSQL, nil
	case "oracle", "go-ora":
		return DialectOracle, nil
	default:
		return "", fmt.Errorf("unsupported metadata dialect: %q", name)
	}
}

// Rebind converts '?' positional placeholders into engine-native placeholders
// ($1..$N for PostgreSQL, :1..:N for Oracle), skipping single-quoted literals.
func (d Dialect) Rebind(query string) string {
	if d == DialectSQLite || d == DialectMySQL {
		return query
	}
	var b strings.Builder
	b.Grow(len(query) + 16)
	idx := 1
	inSingle := false
	for i := 0; i < len(query); i++ {
		ch := query[i]
		if ch == '\'' {
			b.WriteByte(ch)
			if inSingle && i+1 < len(query) && query[i+1] == '\'' {
				// Escaped single quote ''
				b.WriteByte(query[i+1])
				i++
				continue
			}
			inSingle = !inSingle
			continue
		}
		if !inSingle && ch == '?' {
			if d == DialectPostgreSQL {
				fmt.Fprintf(&b, "$%d", idx)
			} else {
				fmt.Fprintf(&b, ":%d", idx)
			}
			idx++
			continue
		}
		b.WriteByte(ch)
	}
	return b.String()
}

// MapType translates a logical schema type into a dialect-specific SQL type.
func (d Dialect) MapType(logical string) string {
	upper := strings.ToUpper(strings.TrimSpace(logical))
	switch d {
	case DialectOracle:
		switch {
		case strings.HasPrefix(upper, "VARCHAR("):
			return "VARCHAR2" + upper[len("VARCHAR"):]
		case upper == "SMALLINT":
			return "NUMBER(5)"
		case upper == "INTEGER":
			return "NUMBER(10)"
		case upper == "BIGINT":
			return "NUMBER(19)"
		case upper == "CLOB_TEXT":
			return "CLOB"
		default:
			return upper
		}
	case DialectMySQL:
		if upper == "CLOB_TEXT" {
			return "LONGTEXT"
		}
		return upper
	default: // sqlite, postgres
		if upper == "CLOB_TEXT" {
			return "TEXT"
		}
		return upper
	}
}

// TableSuffix returns engine-specific table options (e.g., InnoDB utf8mb4 for MySQL).
func (d Dialect) TableSuffix() string {
	if d == DialectMySQL {
		return " ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci"
	}
	return ""
}
