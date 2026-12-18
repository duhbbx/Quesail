package ticket

import (
	"fmt"
	"strings"
)

func qualifyObjectSQLName(schema, name, driverKey string) string {
	n := strings.TrimSpace(name)
	s := strings.TrimSpace(schema)
	d := strings.ToLower(strings.TrimSpace(driverKey))
	quote := func(id string) string {
		if id == "" || strings.HasPrefix(id, `"`) || strings.HasPrefix(id, "`") {
			return id
		}
		if strings.Contains(d, "mysql") || strings.Contains(d, "mariadb") || strings.Contains(d, "tidb") {
			return "`" + strings.ReplaceAll(id, "`", "``") + "`"
		}
		return `"` + strings.ReplaceAll(id, `"`, `""`) + `"`
	}
	if s != "" && !strings.Contains(n, ".") {
		return quote(s) + "." + quote(n)
	}
	return quote(n)
}

func sqlObjectKeyword(kind string) string {
	switch strings.ToLower(strings.TrimSpace(kind)) {
	case "table":
		return "TABLE"
	case "view":
		return "VIEW"
	case "materialized_view":
		return "MATERIALIZED VIEW"
	case "function":
		return "FUNCTION"
	case "procedure":
		return "PROCEDURE"
	case "trigger":
		return "TRIGGER"
	case "package":
		return "PACKAGE"
	default:
		return "OBJECT"
	}
}

func startsWithCreateOrReplace(ddl string) bool {
	trimmed := strings.ToUpper(strings.TrimSpace(ddl))
	return strings.HasPrefix(trimmed, "CREATE OR REPLACE")
}

// BuildExactObjectRollbackSQL reconstructs rollback DDL from saved BeforeDDL object snapshots in reverse order.
func BuildExactObjectRollbackSQL(payload Payload, driverKey string) (sqlText string, source string) {
	if len(payload.ObjectDiffs) == 0 {
		return "", ""
	}
	var stmts []string
	var usedBeforeDDL bool
	var droppedNew bool

	for i := len(payload.ObjectDiffs) - 1; i >= 0; i-- {
		d := payload.ObjectDiffs[i]
		kindUpper := sqlObjectKeyword(d.ObjectKind)
		if kindUpper == "OBJECT" {
			continue
		}
		qualName := qualifyObjectSQLName(d.Schema, d.ObjectName, driverKey)

		if !d.ExistedBefore {
			stmts = append(stmts, fmt.Sprintf("DROP %s IF EXISTS %s;", kindUpper, qualName))
			droppedNew = true
			continue
		}

		before := strings.TrimSpace(d.BeforeDDL)
		if before == "" {
			continue
		}
		if d.ObjectKind == "table" && strings.EqualFold(d.ChangeType, "alter") {
			// Active altered tables hold live rows; include exact pre-change snapshot as guarded reference.
			stmts = append(stmts, fmt.Sprintf("-- 变更前原表定义快照 (%s):\n-- %s",
				qualName, strings.ReplaceAll(before, "\n", "\n-- ")))
			continue
		}
		if !startsWithCreateOrReplace(before) && d.ObjectKind != "table" {
			stmts = append(stmts, fmt.Sprintf("DROP %s IF EXISTS %s;", kindUpper, qualName))
		}
		if !strings.HasSuffix(before, ";") {
			before += ";"
		}
		stmts = append(stmts, before)
		usedBeforeDDL = true
	}

	if len(stmts) == 0 {
		return "", ""
	}
	switch {
	case usedBeforeDDL && droppedNew:
		source = "BeforeDDL + DROP 新建对象"
	case usedBeforeDDL:
		source = "BeforeDDL 原定义精确还原"
	default:
		source = "新建对象逆向 DROP"
	}
	return strings.Join(stmts, "\n\n"), source
}
