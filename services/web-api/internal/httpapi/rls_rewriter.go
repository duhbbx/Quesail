package httpapi

import (
	"regexp"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

// RLSPolicy enforces mandatory row-level predicate injection on read queries.
type RLSPolicy struct {
	ID        string   `json:"id"`
	Name      string   `json:"name"`
	Enabled   bool     `json:"enabled"`
	AssetID   string   `json:"assetId,omitempty"`   // empty = all assets
	TableName string   `json:"tableName"`           // e.g. orders or public.orders
	Roles     []string `json:"roles,omitempty"`     // empty = all non-superadmin users
	Predicate string   `json:"predicate"`           // e.g. tenant_id = {{user.id}} or owner = {{user.username}}
}

func escapeSQLLiteral(val string) string {
	return "'" + strings.ReplaceAll(val, "'", "''") + "'"
}

func renderRLSPredicate(tpl string, actor *rbac.Principal) string {
	if actor == nil {
		return tpl
	}
	out := tpl
	out = strings.ReplaceAll(out, "{{user.id}}", escapeSQLLiteral(actor.User.ID))
	out = strings.ReplaceAll(out, "{{user.username}}", escapeSQLLiteral(actor.User.Username))
	out = strings.ReplaceAll(out, "{{user.email}}", escapeSQLLiteral(actor.User.Email))
	return out
}

func actorMatchesRoles(actor *rbac.Principal, roles []string) bool {
	if len(roles) == 0 {
		return true
	}
	if actor == nil {
		return false
	}
	want := map[string]bool{}
	for _, r := range roles {
		if clean := strings.ToLower(strings.TrimSpace(r)); clean != "" {
			want[clean] = true
		}
	}
	for _, ar := range actor.Roles {
		if want[strings.ToLower(ar.RoleCode)] || want[strings.ToLower(ar.RoleName)] {
			return true
		}
	}
	return false
}

// RewriteSQLWithRLS wraps matched table references in a filtered subquery for read-only SELECT/WITH queries.
// Returns the rewritten SQL and the list of applied policy names.
func RewriteSQLWithRLS(sqlText, assetID string, actor *rbac.Principal, policies []RLSPolicy) (string, []string) {
	if len(policies) == 0 || (actor != nil && actor.IsSuperAdmin) {
		return sqlText, nil
	}
	trimmed := stripSQLCommentsPrefix(sqlText)
	upper := strings.ToUpper(trimmed)
	if !strings.HasPrefix(upper, "SELECT") && !strings.HasPrefix(upper, "WITH") {
		return sqlText, nil
	}
	rewritten := sqlText
	applied := []string{}
	for _, pol := range policies {
		if !pol.Enabled || strings.TrimSpace(pol.TableName) == "" || strings.TrimSpace(pol.Predicate) == "" {
			continue
		}
		if pol.AssetID != "" && pol.AssetID != assetID {
			continue
		}
		if !actorMatchesRoles(actor, pol.Roles) {
			continue
		}
		tbl := strings.TrimSpace(pol.TableName)
		pred := renderRLSPredicate(strings.TrimSpace(pol.Predicate), actor)
		// Matches FROM/JOIN [schema.]table [AS alias | alias] ensuring we do not double-wrap a subquery.
		pat := `(?i)\b(FROM|JOIN)\s+((?:[A-Za-z0-9_"]+\.)?"?` + regexp.QuoteMeta(tbl) + `"?)(?:\s+(?:AS\s+)?([A-Za-z_][A-Za-z0-9_]*))?`
		re, err := regexp.Compile(pat)
		if err != nil {
			continue
		}
		matched := false
		reserved := map[string]bool{
			"WHERE": true, "JOIN": true, "INNER": true, "LEFT": true, "RIGHT": true, "FULL": true,
			"CROSS": true, "ON": true, "GROUP": true, "ORDER": true, "LIMIT": true, "OFFSET": true,
			"HAVING": true, "UNION": true, "EXCEPT": true, "INTERSECT": true, "SET": true,
		}
		baseAlias := tbl
		if dot := strings.LastIndexByte(tbl, '.'); dot >= 0 && dot+1 < len(tbl) {
			baseAlias = tbl[dot+1:]
		}
		baseAlias = strings.Trim(baseAlias, `"`)
		rewritten = re.ReplaceAllStringFunc(rewritten, func(m string) string {
			sub := re.FindStringSubmatch(m)
			if len(sub) < 3 {
				return m
			}
			kw := sub[1]
			tblExpr := sub[2]
			alias := ""
			trailing := ""
			if len(sub) >= 4 && sub[3] != "" {
				if reserved[strings.ToUpper(sub[3])] {
					trailing = " " + sub[3]
					alias = baseAlias
				} else {
					alias = sub[3]
				}
			} else {
				alias = baseAlias
			}
			matched = true
			return kw + " (SELECT * FROM " + tblExpr + " WHERE (" + pred + ")) AS " + alias + trailing
		})
		if matched {
			applied = append(applied, firstString(pol.Name, pol.ID))
		}
	}
	return rewritten, applied
}
